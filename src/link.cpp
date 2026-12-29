#include "link.h"
#include "board.h"
#include "ota.h"
#include "switch.h"
#include "trust.h"
#include <NimBLEDevice.h>
#include <Preferences.h>
#include <WiFi.h>
#ifdef BUDDY_CYD
#include <esp_bt.h>
#endif
#include <atomic>
#include <mbedtls/base64.h>
#include <mbedtls/gcm.h>
#include <memory>
#include <new>

namespace {
constexpr char serviceId[] = "7857e861-08df-4c18-a9c6-77db6b951501";
constexpr char channelId[] = "7857e861-08df-4c18-a9c6-77db6b951502";
constexpr char helloId[] = "7857e861-08df-4c18-a9c6-77db6b951503";
Preferences prefs;
constexpr int peers = board::automaticLinks ? trust::capacity : 1;
constexpr uint16_t absent = 0xffff;
struct Connection {
  std::atomic<uint32_t> generation{0};
  std::atomic<uint16_t> handle{absent}, width{20};
  String challenge; // Only accessed on the NimBLE callback thread.
} connections[peers];
uint32_t windowEnd = 0, pairGeneration = 0;
int pairIndex = -1;
bool comparing = false;
NimBLECharacteristic *channel, *hello;
WiFiServer server(7718, peers);
WiFiClient clients[peers];
FeedSelection selection;
struct Session;
Session *primary = nullptr, *responding = nullptr;
void sendBle(int index, uint32_t epoch, const String &wire) {
  if (index < 0 || index >= peers)
    return;
  auto &peer = connections[index];
  size_t width = peer.width.load();
  for (size_t i = 0; i < wire.length(); i += width) {
    auto handle = peer.handle.load();
    if (handle == absent || peer.generation.load() != epoch)
      return;
    auto *packet = ble_hs_mbuf_from_flat((const uint8_t *)wire.c_str() + i,
                                         std::min(width, wire.length() - i));
    if (!packet ||
        ble_gattc_notify_custom(handle, channel->getHandle(), packet))
      return;
    delay(10);
  }
}
QueueHandle_t queue;
bool configured;
#ifdef BOARD_HAS_PSRAM
constexpr size_t maxPacket = 512, queueDepth = 32, maxPayload = 65536;
#else
constexpr size_t maxPacket = 240, queueDepth = 12, maxPayload = bleChunk + 1;
#endif
constexpr size_t maxWire = 25 + 4 * ((maxPayload + 28 + 2) / 3);
struct Packet {
  uint8_t index;
  uint32_t generation;
  uint16_t size;
  uint8_t bytes[maxPacket];
};
String encode(const uint8_t *src, size_t n) {
  size_t len = 0;
  auto data = std::unique_ptr<uint8_t[]>(new (std::nothrow)
                                             uint8_t[4 * ((n + 2) / 3) + 1]);
  if (!data ||
      mbedtls_base64_encode(data.get(), 4 * ((n + 2) / 3) + 1, &len, src, n))
    return "";
  return String((char *)data.get());
}
struct Reader {
  String line;
  bool dropped = false;
  bool push(char c) {
    if (c == '\n') {
      bool ready = !dropped && line.length();
      dropped = false;
      if (!ready)
        line = "";
      return ready;
    }
    if (!dropped && c != '\r' && (line.length() >= maxWire || !line.concat(c)))
      dropped = true;
    return false;
  }
};
#ifdef BOARD_HAS_PSRAM
Reader usb;
LinkPolicy policy;
bool plainUsb, usbFeed;
uint32_t usbSeen;
#endif

// Authenticate the connection challenge, direction and ordered frame number.
// A fresh host nonce binds replies to this connection even with a spoofed
// peripheral.
struct Session {
  Reader reader;
  String challenge, host;
  uint32_t rx = 0, tx = 0;
  int slot = -1, index = 0;
  Link transport = BLE;
  uint32_t seen = 0, lastSnapshot = 0;
  bool attached() const {
    return transport != BLE || (epoch == connections[index].generation.load() &&
                                connections[index].handle.load() != absent);
  }
  bool fresh() const {
    return slot >= 0 && attached() && lastSnapshot &&
           millis() - lastSnapshot < 30000;
  }
  uint32_t epoch = 0;
  void reset(String nonce) {
    slot = -1;
    lastSnapshot = 0;
    seen = millis();
#ifndef BOARD_HAS_PSRAM
    clearFragments();
#endif
    reader = Reader();
    challenge = nonce;
    host = "";
    rx = tx = 0;
  }
  void feed(char c, Link link) {
    if (!ota::accepts(link) || !reader.push(c))
      return;
    receive(std::move(reader.line), link);
  }
  void receive(String line, Link link) {
    if (challenge.length() != 24 || !attached())
      return;
    if (link == BLE &&
        (line.startsWith("PAIR1 ") || line.startsWith("OPEN1 "))) {
      if (!pairingOpen() || slot >= 0 || comparing ||
          (pairIndex >= 0 && pairIndex != index) || line.length() > 100) {
        sendBle(index, epoch, "DENIED\n");
        return;
      }
      pairIndex = index;
      pairGeneration = epoch;
      String answer = trust::process(line, challenge);
      if (answer == "COMPARE") {
        comparing = true;
        pairGeneration = epoch;
        windowEnd = millis() + 60000;
      }
      sendBle(index, epoch, answer + "\n");
      return;
    }
    if (link == BLE && pairingOpen())
      return;
    if (line.length() < 65 || line[24] != ':')
      return;
    String peer = line.substring(0, 24);
    if (host.length() && host != peer)
      return;
    size_t n = 0;
    auto buf =
        std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[line.length()]);
    if (!buf ||
        mbedtls_base64_decode(buf.get(), line.length(), &n,
                              (uint8_t *)line.c_str() + 25,
                              line.length() - 25) ||
        n <= 28 || n > maxPayload + 28)
      return;
    String aad = challenge + ":" + peer + ":in:" + String(rx);
    auto plain =
        std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[n - 28 + 1]);
    if (!plain)
      return;
    int authenticated = -1;
    for (int i = 0; i < trust::capacity; ++i) {
      if (slot >= 0 && i != slot)
        continue;
      auto *k = trust::keyAt(i);
      if (!k)
        continue;
      // ESP32 GCM state must not be reused after a failed authentication.
      mbedtls_gcm_context ctx;
      mbedtls_gcm_init(&ctx);
      int result = mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, k, 256);
      if (!result)
        result = mbedtls_gcm_auth_decrypt(
            &ctx, n - 28, buf.get(), 12, (uint8_t *)aad.c_str(), aad.length(),
            buf.get() + n - 16, 16, buf.get() + 12, plain.get());
      mbedtls_gcm_free(&ctx);
      if (!result) {
        authenticated = i;
        break;
      }
    }
    if (authenticated < 0)
      return;
    if (pairingOpen() || (ota::active() && primary != this))
      return;
    slot = authenticated;
    seen = millis();
    plain[n - 28] = 0;
    rx++;
    host = peer;
    responding = this;
#ifndef BOARD_HAS_PSRAM
    if (primary && primary != this && primary->fresh())
      return;
    primary = this;
#endif
    if (plain[0] == 4) {
      if (primary == this)
        ota::receive(link, plain.get() + 1, n - 29);
      return;
    }
    if (ota::active())
      return;
#ifdef BOARD_HAS_PSRAM
    // A status check must not claim the display or steal later replies.
    receiveLine(String((char *)plain.get()), link);
    if (ota::active())
      primary = this;
#else
    receiveRadioFrame(plain.get(), n - 28, link);
#endif
  }
  void send(const String &line, Link link) {
    auto *key = trust::keyAt(slot);
    if (!key || !host.length() || !attached())
      return;
    String aad = challenge + ":" + host + ":out:" + String(tx);
    size_t n = line.length();
    auto buf = std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[n + 28]);
    if (!buf)
      return;
    esp_fill_random(buf.get(), 12);
    mbedtls_gcm_context ctx;
    mbedtls_gcm_init(&ctx);
    int result = mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, 256);
    if (!result)
      result = mbedtls_gcm_crypt_and_tag(
          &ctx, MBEDTLS_GCM_ENCRYPT, n, buf.get(), 12, (uint8_t *)aad.c_str(),
          aad.length(), (uint8_t *)line.c_str(), buf.get() + 12, 16,
          buf.get() + 12 + n);
    mbedtls_gcm_free(&ctx);
    if (result)
      return;
    tx++;
    String wire = encode(buf.get(), n + 28) + "\n";
    if (link == WIFI) {
      clients[index].print(wire);
      return;
    }
    if (link == USB) {
      if (wire.length() % 64 == 0)
        wire = wire.substring(0, wire.length() - 1) + " \n";
      Serial.print(wire);
      Serial.flush();
      return;
    }
    sendBle(index, epoch, wire);
  }
} ble[peers], wifi[peers];
#ifdef BOARD_HAS_PSRAM
Session cable;
#endif
String nonce() {
  uint8_t bytes[16];
  esp_fill_random(bytes, sizeof(bytes));
  return encode(bytes, sizeof(bytes));
}
class Callbacks : public NimBLEServerCallbacks,
                  public NimBLECharacteristicCallbacks {
  int find(uint16_t handle) {
    for (int i = 0; i < peers; i++)
      if (connections[i].handle.load() == handle)
        return i;
    return -1;
  }
  void onConnect(NimBLEServer *server, ble_gap_conn_desc *conn) override {
    int i = find(absent);
    if (i < 0) {
      server->disconnect(conn->conn_handle);
      return;
    }
    auto &peer = connections[i];
    peer.width.store(20);
    peer.challenge = nonce();
    Packet p = {};
    p.index = i;
    p.generation = ++peer.generation;
    peer.handle.store(conn->conn_handle);
    if (peer.challenge.length() != 24) {
      server->disconnect(conn->conn_handle);
      return;
    }
    memcpy(p.bytes, peer.challenge.c_str(), 24);
    if (xQueueSend(queue, &p, 0) != pdTRUE) {
      server->disconnect(conn->conn_handle);
      return;
    }
    server->setDataLen(conn->conn_handle, 251);
    server->updateConnParams(conn->conn_handle, 12, 24, 0, 500);
    if (server->getConnectedCount() < peers)
      server->startAdvertising();
  }
  void onRead(NimBLECharacteristic *c, ble_gap_conn_desc *desc) override {
    int i = find(desc->conn_handle);
    if (c == hello && i >= 0) {
      const String &value = connections[i].challenge;
      c->setValue((const uint8_t *)value.c_str(), value.length());
    }
  }
  void onMTUChange(uint16_t mtu, ble_gap_conn_desc *desc) override {
    int i = find(desc->conn_handle);
    if (i >= 0 && mtu >= 23)
      connections[i].width.store(std::min<int>(240, mtu - 3));
  }
  void onDisconnect(NimBLEServer *, ble_gap_conn_desc *desc) override {
    int i = find(desc->conn_handle);
    if (i >= 0) {
      connections[i].handle.store(absent);
      ++connections[i].generation;
    }
  }
  void onWrite(NimBLECharacteristic *c, ble_gap_conn_desc *desc) override {
    int i = find(desc->conn_handle);
    auto value = c->getValue();
    if (i < 0 || !value.size() || value.size() > maxPacket)
      return;
    Packet p = {};
    p.index = i;
    p.generation = connections[i].generation.load();
    p.size = value.size();
    memcpy(p.bytes, value.data(), p.size);
    xQueueSend(queue, &p, pdMS_TO_TICKS(200));
  }
} callbacks;
} // namespace
const char *linkName(Link l) {
  return l == USB ? "USB" : l == BLE ? "BLE" : "WiFi";
}
String stationAddress() {
  return WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : "";
}
bool configureNetwork(JsonObjectConst config) {
  if (!config["ssid"].is<const char *>() || !config["pass"].is<const char *>())
    return false;
  JsonString name = config["ssid"], password = config["pass"];
  if (name.size() < 1 || name.size() > 32 || password.size() < 8 ||
      password.size() > 63 || strlen(name.c_str()) != name.size() ||
      strlen(password.c_str()) != password.size())
    return false;
  // Use one record so a power interruption cannot mix two networks.
  String record;
  serializeJson(config, record);
  if (record.length() > 768 ||
      prefs.putString("network", record) != record.length())
    return false;
  return board::automaticLinks || prefs.putBool("preferBLE", false);
}
bool pairDevice(JsonObjectConst config) {
  const char *k = config["key"] | "";
  uint8_t decoded[32];
  size_t len = 0;
  if (strlen(k) != 44 ||
      mbedtls_base64_decode(decoded, 32, &len, (const uint8_t *)k, 44) ||
      len != 32)
    return false;
  String name = config["ssid"] | "", password = config["pass"] | "";
  if (name.length() > 32 || password.length() > 63 ||
      (name.length() && password.length() < 8))
    return false;
  if (!trust::recover(decoded))
    return false;
  prefs.putString("network", "");
  prefs.putString("ssid", name);
  prefs.putString("pass", password);
  if (!board::automaticLinks)
    prefs.putBool("preferBLE", false);
  return true;
}
static bool startBluetooth() {
  queue = xQueueCreate(queueDepth, sizeof(Packet));
  if (!queue)
    return false;
  NimBLEDevice::init("ORC Buddy");
  auto *s = NimBLEDevice::createServer();
  s->setCallbacks(&callbacks, false);
  auto *service = s->createService(serviceId);
  channel = service->createCharacteristic(
      channelId, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR |
                     NIMBLE_PROPERTY::NOTIFY);
  channel->setCallbacks(&callbacks);
  hello = service->createCharacteristic(helloId, NIMBLE_PROPERTY::READ);
  hello->setCallbacks(&callbacks);
  service->start();
  auto *ad = NimBLEDevice::getAdvertising();
  ad->addServiceUUID(serviceId);
  ad->setScanResponse(true);
  return ad->start();
}

bool bluetoothActive() { return queue != nullptr; }
bool wifiActive() { return WiFi.getMode() != WIFI_OFF; }
bool networkSaved() { return configured; }
bool switchRadio() {
  if (board::automaticLinks || !configured || pairingOpen() ||
      !prefs.putBool("preferBLE", !bluetoothActive()))
    return false;
  ESP.restart();
  return true;
}

static bool startWifi() {
  String name = prefs.getString("ssid", "");
  String password = prefs.getString("pass", "");
  String record = prefs.getString("network", "");
  if (record.length()) {
    StaticJsonDocument<1024> network;
    if (deserializeJson(network, record))
      return false;
    name = network["ssid"].as<String>();
    password = network["pass"].as<String>();
  }
  if (!name.length())
    return false;
  WiFi.persistent(false);
  if (!WiFi.mode(WIFI_STA))
    return false;
  WiFi.setAutoReconnect(true);
  WiFi.begin(name.c_str(), password.c_str());
  server.begin();
  return true;
}
bool beginLinks() {
  for (int i = 0; i < peers; ++i) {
    ble[i].index = wifi[i].index = i;
    wifi[i].transport = WIFI;
  }
#ifdef BUDDY_BENCH
  // Isolate test keys, network configuration and radio preference.
  if (!prefs.begin("orc-bench", false))
#else
  if (!prefs.begin("orc-buddy", false))
#endif
    return false;
  trust::begin(prefs);
  configured = prefs.getString("network", "").length() ||
               prefs.getString("ssid", "").length();
#ifdef BOARD_HAS_PSRAM
  cable.transport = USB;
  return true;
#else
  if (!configured || prefs.getBool("preferBLE", false))
    return startBluetooth();
  if (esp_bt_controller_mem_release(ESP_BT_MODE_BTDM) != ESP_OK)
    return false;
  return startWifi();
#endif
}
#ifdef BUDDY_DEEP_SLEEP
void stopLinksForSleep() {
  if (WiFi.getMode() != WIFI_OFF) {
    for (auto &client : clients)
      client.stop();
    server.end();
    WiFi.mode(WIFI_OFF);
  }
  if (bluetoothActive())
    NimBLEDevice::deinit();
}
#endif
void reply(Link link, const String &line) {
  if (link == USB) {
#ifdef BOARD_HAS_PSRAM
    if (!plainUsb && (responding == &cable || primary == &cable)) {
      cable.send(line, USB);
      return;
    }
#endif
    // A full final USB packet can leave the host waiting for the next write.
    // JSON permits trailing whitespace. End each frame with a short packet.
    String frame = line;
    if ((frame.length() + 1) % 64 == 0)
      frame += ' ';
    frame += '\n';
    Serial.write((const uint8_t *)frame.c_str(), frame.length());
    // A reconnect can otherwise leave a reply queued until the next write.
    Serial.flush();
  } else {
    Session *destination = responding ? responding : primary;
    if (destination && destination->transport == link)
      destination->send(line, link);
  }
}
void loseSession(Session &s) {
  if (primary == &s) {
    primary = nullptr;
    ota::disconnected(s.transport);
    linkEnded(s.transport);
  }
  s.reset("");
}
#ifdef BOARD_HAS_PSRAM
static bool setRadio(Radio next) {
  if (policy.radio == next)
    return true;
  if (wifiActive()) {
    WiFi.setAutoReconnect(false);
    server.end();
    for (auto &client : clients)
      client.stop();
    for (auto &peer : wifi)
      loseSession(peer);
    if (!WiFi.mode(WIFI_OFF))
      return false;
  }
  if (bluetoothActive()) {
    NimBLEDevice::deinit(true);
    if (NimBLEDevice::getInitialized())
      return false;
    for (auto &connection : connections) {
      connection.handle.store(absent);
      ++connection.generation;
    }
    for (auto &peer : ble)
      loseSession(peer);
    vQueueDelete(queue);
    queue = nullptr;
  }
  policy.started(Radio::Off, millis());
  if ((next == Radio::Bluetooth && !startBluetooth()) ||
      (next == Radio::Wifi && !startWifi()))
    return false;
  policy.started(next, millis());
  return true;
}
LinkMode connectionMode() { return policy.mode; }
bool chooseConnection(LinkMode mode) {
  if (pairingOpen() || ota::active() || (mode == LinkMode::Wifi && !configured))
    return false;
  if (primary && primary->fresh() && mode != policy.mode) {
    String change =
        String("{\"ack\":\"link_mode\",\"mode\":") + int(mode) + "}";
    primary->send(change, primary->transport);
  }
  policy.mode = mode;
  if (!policy.usbAllowed()) {
    usbFeed = false;
    loseSession(cable);
    linkEnded(USB);
  }
  selection.target = -1;
  if (mode == LinkMode::Auto && policy.radio != Radio::Wifi)
    policy.hadFeed = true;
  bool live = primary && primary != &cable && primary->fresh();
  return setRadio(policy.next(millis(), usbFeed, live, configured, false));
}
static void pollPower() {
  if (usbFeed && (!Serial.isPlugged() || millis() - usbSeen >= 30000)) {
    usbFeed = false;
    loseSession(cable);
    linkEnded(USB);
  }
  // Give an attached USB bridge a short head start at boot.
  if (policy.radio == Radio::Off && millis() < 5000 && Serial.isPlugged())
    return;
  bool busy = false;
  for (auto &session : ble)
    busy |= session.attached() && millis() - session.seen < 12000;
  for (auto &session : wifi)
    busy |= session.challenge.length() && millis() - session.seen < 12000;
  bool live = primary && primary != &cable && primary->fresh();
  setRadio(policy.next(millis(), usbFeed, live, configured,
                       ota::active() || pairingOpen() || (busy && !usbFeed)));
}
static void handleUsb(String line) {
  if (line == "{\"cmd\":\"usb_hello\"}") {
    if (!policy.usbAllowed() || ota::active() || pairingOpen()) {
      Serial.println("{\"ack\":\"usb_hello\",\"ok\":false}");
      return;
    }
    if (primary == &cable)
      loseSession(cable);
    cable.reset(nonce());
    Serial.println("{\"ack\":\"usb_hello\",\"nonce\":\"" + cable.challenge +
                   "\"}");
    return;
  }
  if (line.length() > 24 && line[24] == ':' && line[0] != '{') {
    if (policy.usbAllowed() && !ota::active())
      cable.receive(std::move(line), USB);
    responding = nullptr;
    return;
  }
  plainUsb = true;
  receiveLine(line, USB);
  plainUsb = false;
}
#else
LinkMode connectionMode() { return LinkMode::Auto; }
bool chooseConnection(LinkMode) { return false; }
#endif
void pollLinks() {
#ifdef BOARD_HAS_PSRAM
  for (int i = 0; i < 4096 && Serial.available(); i++) {
    if (usb.push(Serial.read())) {
      handleUsb(std::move(usb.line));
      usb.line = "";
    }
  }
  pollPower();
#else
  pollUsb();
#endif
  if (windowEnd &&
      (int32_t(windowEnd - millis()) <= 0 ||
       (pairIndex >= 0 &&
        pairGeneration != connections[pairIndex].generation.load())))
    decidePairing(false);
  bool networkReady = WiFi.status() == WL_CONNECTED;
  for (int i = 0; i < peers; i++) {
    auto &s = ble[i];
    if (s.challenge.length() && !s.attached())
      loseSession(s);
    if (s.challenge.length() && millis() - s.seen > 35000 && !pairingOpen() &&
        !(primary == &s && ota::active())) {
      auto handle = connections[i].handle.load();
      if (handle != absent)
        NimBLEDevice::getServer()->disconnect(handle);
      loseSession(s);
    }
    if (wifi[i].challenge.length() &&
        (!networkReady || !clients[i].connected() ||
         (millis() - wifi[i].seen > 30000 &&
          !(ota::active() && primary == &wifi[i])))) {
      clients[i].stop();
      loseSession(wifi[i]);
    }
  }
  Packet p;
  for (int j = 0; queue && j < 16 && xQueueReceive(queue, &p, 0) == pdTRUE;
       j++) {
    int i = p.index;
    if (i >= peers || p.generation != connections[i].generation.load())
      continue;
    auto &s = ble[i];
    if (!p.size) {
      loseSession(s);
      s.epoch = p.generation;
      s.reset(String((char *)p.bytes));
    }
    if (s.epoch != p.generation)
      continue;
    for (int k = 0; k < p.size; k++)
      s.feed(p.bytes[k], BLE);
    responding = nullptr;
  }
  if (!networkReady)
    return;
  for (int i = 0; i < peers; ++i) {
    auto &client = clients[i];
    if (!client.connected()) {
      if (!server.hasClient())
        continue;
      client = server.available();
      if (!client)
        continue;
      loseSession(wifi[i]);
      wifi[i].reset(nonce());
      client.println(wifi[i].challenge);
    }
    for (int k = 0; k < 4096 && client.available(); k++) {
      int c = client.read();
      if (c < 0)
        break;
      wifi[i].feed(c, WIFI);
    }
    responding = nullptr;
  }
}

int connectedComputer() {
  return primary && primary->fresh() ? primary->slot : -1;
}
int pendingComputer() { return selection.target; }
void selectComputer(int index) {
  if (board::automaticLinks && trust::keyAt(index)) {
#ifdef BOARD_HAS_PSRAM
    if (index != connectedComputer() &&
        (usbFeed || policy.mode == LinkMode::Offline ||
         policy.mode == LinkMode::Cable))
      chooseConnection(LinkMode::Bluetooth);
#endif
    selection.select(index, connectedComputer());
  }
}
const char *computerTransport(int index) {
  if (index >= 0 && index == connectedComputer())
    return primary->transport == USB   ? "USB"
           : primary->transport == BLE ? "BLE"
                                       : "Wi-Fi";
  for (int i = 0; i < peers; i++) {
    if (ble[i].slot == index && ble[i].fresh())
      return "BLE";
    if (wifi[i].slot == index && wifi[i].fresh())
      return "Wi-Fi";
  }
  return "Offline";
}
int inboundComputer() { return responding ? responding->slot : -1; }
bool acceptFeed(Link link) {
#ifdef BOARD_HAS_PSRAM
  if (link == USB)
    return policy.usbAllowed() && !pairingOpen() &&
           (primary == nullptr || primary == &cable || canChangeComputer()) &&
           (selection.target < 0 || selection.target == inboundComputer());
  if (usbFeed || policy.mode == LinkMode::Offline)
    return false;
#endif
  if (link == USB)
    return true;
  if (!responding)
    return false;
  if (responding == primary)
    return true;
  if (primary && primary->fresh() && responding->slot == primary->slot)
    return false;
  return selection.accepts(responding->slot, connectedComputer(),
                           !canChangeComputer());
}
void commitFeed(Link link) {
  if (link == USB) {
#ifdef BOARD_HAS_PSRAM
    usbSeen = millis();
    usbFeed = true;
    primary = responding;
    if (primary) {
      primary->lastSnapshot = usbSeen;
      selection.commit(primary->slot);
    }
#else
    primary = nullptr;
#endif
    return;
  }
  if (!responding)
    return;
  responding->lastSnapshot = millis();
  primary = responding;
  selection.commit(primary->slot);
}
void standbyFeed() {
  if (responding)
    responding->lastSnapshot = millis();
}
bool acceptsControl() {
  return !responding || primary == responding || !primary;
}
bool pairingOpen() { return windowEnd && int32_t(windowEnd - millis()) > 0; }
void openPairing() {
  if (!bluetoothActive())
    return;
  trust::cancel();
  comparing = false;
  pairIndex = -1;
  selection.target = -1;
  primary = nullptr;
  windowEnd = millis() + 90000;
  for (auto &client : clients)
    client.stop();
  auto *server = NimBLEDevice::getServer();
  for (auto id : server->getPeerDevices())
    server->disconnect(id);
}
bool decidePairing(bool allow) {
  bool same = comparing && pairIndex >= 0 &&
              pairGeneration == connections[pairIndex].generation.load() &&
              pairingOpen();
  bool ok = allow && same && trust::accept();
  windowEnd = 0;
  comparing = false;
  trust::cancel();
  if (same)
    sendBle(pairIndex, pairGeneration, ok ? "ACCEPTED\n" : "DENIED\n");
  pairIndex = -1;
  return ok;
}
bool revokeComputer(int index) {
  if (!trust::forget(index))
    return false;
  selection.forget(index);
#ifdef BOARD_HAS_PSRAM
  if (cable.slot == index) {
    usbFeed = false;
    loseSession(cable);
  }
#endif
  for (int i = 0; i < peers; i++) {
    if (wifi[i].slot == index) {
      clients[i].stop();
      loseSession(wifi[i]);
    }
    if (ble[i].slot == index) {
      auto handle = connections[i].handle.load();
      if (handle != absent)
        NimBLEDevice::getServer()->disconnect(handle);
      loseSession(ble[i]);
    }
  }
  return true;
}
