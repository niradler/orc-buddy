#include "link.h"
#include "board.h"
#include "trust.h"
#include <NimBLEDevice.h>
#include <Preferences.h>
#ifdef BUDDY_WIFI
#include <WiFi.h>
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
std::atomic<uint32_t> generation{0};
uint32_t windowEnd = 0, pairGeneration = 0, lastActivity = 0;
int owner = -1;
bool comparing = false;
NimBLECharacteristic *channel, *hello;
#ifdef BUDDY_WIFI
WiFiServer server(7718, 1);
WiFiClient client;
uint32_t lastWifi;
#endif
std::atomic<uint16_t> notifySize{20};
void sendBle(const String &wire) {
  const size_t width = notifySize.load();
  for (size_t i = 0; i < wire.length(); i += width) {
    channel->notify((const uint8_t *)wire.c_str() + i,
                    std::min(width, wire.length() - i));
    delay(10);
  }
}
QueueHandle_t queue;
#ifdef BOARD_HAS_PSRAM
constexpr size_t maxPacket = 512, queueDepth = 32, maxPayload = 65536;
#else
constexpr size_t maxPacket = 240, queueDepth = 12, maxPayload = bleChunk + 1;
#endif
constexpr size_t maxWire = 25 + 4 * ((maxPayload + 28 + 2) / 3);
struct Packet {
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
    if (line.length() >= maxWire)
      dropped = true;
    if (!dropped && c != '\r' && !line.concat(c))
      dropped = true;
    return false;
  }
};
#ifdef BOARD_HAS_PSRAM
Reader usb;
#endif

// Authenticate the connection challenge, direction and ordered frame number.
// A fresh host nonce binds replies to this connection even with a spoofed
// peripheral.
struct Session {
  Reader reader;
  String challenge, host;
  uint32_t rx = 0, tx = 0;
  int slot = -1;
  uint32_t epoch = 0;
  void reset(String nonce) {
    slot = -1;
#ifndef BOARD_HAS_PSRAM
    clearFragments();
#endif
    reader = Reader();
    challenge = nonce;
    host = "";
    rx = tx = 0;
  }
  void feed(char c, Link link) {
    if (!reader.push(c))
      return;
    String line = std::move(reader.line);
    if (challenge.length() != 24 || (link == BLE && epoch != generation.load()))
      return;
    if (link == BLE &&
        (line.startsWith("PAIR1 ") || line.startsWith("OPEN1 "))) {
      if (!pairingOpen() || slot >= 0 || comparing ||
          epoch != generation.load() || line.length() > 100) {
        sendBle("DENIED\n");
        return;
      }
      String answer = trust::process(line, challenge);
      if (answer == "COMPARE") {
        comparing = true;
        pairGeneration = epoch;
        windowEnd = millis() + 60000;
      }
      sendBle(answer + "\n");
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
    if (owner >= 0 && owner != authenticated && millis() - lastActivity < 30000)
      return;
    if (pairingOpen())
      return;
    slot = owner = authenticated;
    lastActivity = millis();
    plain[n - 28] = 0;
    rx++;
    host = peer;
#ifdef BOARD_HAS_PSRAM
#ifdef BUDDY_WIFI
    if (link == WIFI)
      lastWifi = millis();
#endif
    receiveLine(String((char *)plain.get()), link);
#else
    receiveBleFrame(plain.get(), n - 28);
#endif
  }
  void send(const String &line, Link link) {
    auto *key = trust::keyAt(slot);
    if (!key || owner != slot || !host.length() ||
        (link == BLE && epoch != generation.load()))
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
#ifdef BUDDY_WIFI
    if (link == WIFI) {
      client.print(wire);
      return;
    }
#endif
    sendBle(wire);
  }
} ble;
#ifdef BUDDY_WIFI
Session wifi;
#endif
String nonce() {
  uint8_t bytes[16];
  esp_fill_random(bytes, sizeof(bytes));
  return encode(bytes, sizeof(bytes));
}
class Callbacks : public NimBLEServerCallbacks,
                  public NimBLECharacteristicCallbacks {
  void onConnect(NimBLEServer *server, ble_gap_conn_desc *conn) override {
    // 15–30 ms, no skipped connection events, 5 s supervision timeout.
    server->updateConnParams(conn->conn_handle, 12, 24, 0, 500);
  }
  void onMTUChange(uint16_t mtu, ble_gap_conn_desc *) override {
    if (mtu >= 23)
      notifySize.store(std::min<int>(240, mtu - 3));
  }
  void onDisconnect(NimBLEServer *) override { ++generation; }
  void onConnect(NimBLEServer *) override {
    notifySize.store(20);
    String challenge = nonce();
    Packet p = {};
    p.generation = ++generation;
    if (challenge.length() == 24)
      memcpy(p.bytes, challenge.c_str(), 24);
    xQueueReset(queue);
    xQueueSend(queue, &p, 0);
    hello->setValue((const uint8_t *)challenge.c_str(), challenge.length());
  }
  void onWrite(NimBLECharacteristic *c) override {
    auto value = c->getValue();
    if (!value.size() || value.size() > maxPacket)
      return;
    Packet p = {};
    p.generation = generation.load();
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
#ifdef BUDDY_WIFI
  return WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : "";
#else
  return "";
#endif
}
bool configureNetwork(JsonObjectConst config) {
#ifdef BUDDY_WIFI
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
  return true;
#else
  return false;
#endif
}
bool pairDevice(JsonObjectConst config) {
  const char *k = config["key"] | "";
  uint8_t decoded[32];
  size_t len = 0;
  if (strlen(k) != 44 ||
      mbedtls_base64_decode(decoded, 32, &len, (const uint8_t *)k, 44) ||
      len != 32)
    return false;
#ifdef BUDDY_WIFI
  String name = config["ssid"] | "", password = config["pass"] | "";
  if (name.length() > 32 || password.length() > 63 ||
      (name.length() && password.length() < 8))
    return false;
#else
  if (config.containsKey("ssid") || config.containsKey("pass"))
    return false;
#endif
  if (!trust::recover(decoded))
    return false;
#ifdef BUDDY_WIFI
  prefs.putString("network", "");
  prefs.putString("ssid", name);
  prefs.putString("pass", password);
#endif
  return true;
}
bool beginLinks() {
  prefs.begin("orc-buddy", false);
  trust::begin(prefs);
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
  service->start();
  auto *ad = NimBLEDevice::getAdvertising();
  ad->addServiceUUID(serviceId);
  ad->setScanResponse(true);
  ad->start();
#ifdef BUDDY_WIFI
  String name = prefs.getString("ssid", "");
  String password = prefs.getString("pass", "");
  String record = prefs.getString("network", "");
  if (record.length()) {
    StaticJsonDocument<1024> network;
    if (deserializeJson(network, record))
      return true;
    name = network["ssid"].as<String>();
    password = network["pass"].as<String>();
  }
  if (name.length()) {
    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(name.c_str(), password.c_str());
    server.begin();
  }
#endif
  return true;
}
void reply(Link link, const String &line) {
  if (link == USB) {
    // A full final USB packet can leave the host waiting for the next write.
    // JSON permits trailing whitespace. End each frame with a short packet.
    String frame = line;
    if ((frame.length() + 1) % 64 == 0)
      frame += ' ';
    frame += '\n';
    Serial.write((const uint8_t *)frame.c_str(), frame.length());
    // A reconnect can otherwise leave a reply queued until the next write.
    Serial.flush();
  } else if (link == BLE)
    ble.send(line, link);
#ifdef BUDDY_WIFI
  else
    wifi.send(line, link);
#endif
}
void pollLinks() {
#ifdef BOARD_HAS_PSRAM
  for (int i = 0; i < 4096 && Serial.available(); i++) {
    if (usb.push(Serial.read())) {
      receiveLine(usb.line, USB);
      usb.line = "";
    }
  }
#else
  pollUsb();
#endif
  if (windowEnd && (int32_t(windowEnd - millis()) <= 0 ||
                    (comparing && pairGeneration != generation.load())))
    decidePairing(false);
  if (ble.epoch != generation.load() && ble.slot >= 0) {
    linkEnded(BLE);
    bool release = owner == ble.slot;
#ifdef BUDDY_WIFI
    release = release && wifi.slot != owner;
#endif
    if (release)
      owner = -1;
    ble.reset("");
  }
#ifdef BUDDY_WIFI
  if (wifi.slot >= 0 &&
      (WiFi.status() != WL_CONNECTED || !client.connected())) {
    linkEnded(WIFI);
    if (owner == wifi.slot && ble.slot != owner)
      owner = -1;
    client.stop();
    wifi.reset("");
  }
#endif
  Packet p;
  for (int i = 0; i < 16 && xQueueReceive(queue, &p, 0) == pdTRUE; i++) {
    if (p.generation != generation.load())
      continue;
    if (!p.size) {
      trust::cancel();
      ble.epoch = p.generation;
      ble.reset(String((char *)p.bytes));
    }
    if (ble.epoch != p.generation)
      continue;
    for (int j = 0; j < p.size; j++)
      ble.feed(p.bytes[j], BLE);
  }
#ifdef BUDDY_WIFI
  if (WiFi.status() != WL_CONNECTED)
    return;
  if (!client.connected()) {
    client = server.available();
    if (!client)
      return;
    wifi.reset(nonce());
    client.println(wifi.challenge);
    lastWifi = millis();
  }
  if (millis() - lastWifi > 30000) {
    client.stop();
    return;
  }
  for (int i = 0; i < 4096 && client.available(); i++)
    wifi.feed(client.read(), WIFI);
#endif
}

int connectedComputer() { return millis() - lastActivity < 30000 ? owner : -1; }
bool pairingOpen() { return windowEnd && int32_t(windowEnd - millis()) > 0; }
void openPairing() {
  trust::cancel();
  comparing = false;
  owner = -1;
  windowEnd = millis() + 90000;
#ifdef BUDDY_WIFI
  if (client.connected())
    client.stop();
#endif
  auto *server = NimBLEDevice::getServer();
  for (auto id : server->getPeerDevices())
    server->disconnect(id);
}
bool decidePairing(bool allow) {
  bool same = comparing && pairGeneration == generation.load() && pairingOpen();
  bool ok = allow && same && trust::accept();
  windowEnd = 0;
  comparing = false;
  trust::cancel();
  if (same)
    sendBle(ok ? "ACCEPTED\n" : "DENIED\n");
  return ok;
}
bool revokeComputer(int index) {
  if (!trust::forget(index))
    return false;
  if (owner == index)
    owner = -1;
#ifdef BUDDY_WIFI
  if (wifi.slot == index) {
    client.stop();
    wifi.reset("");
  }
#endif
  if (ble.slot == index) {
    ble.reset("");
    auto *server = NimBLEDevice::getServer();
    for (auto id : server->getPeerDevices())
      server->disconnect(id);
  }
  return true;
}
