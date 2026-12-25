#include "trust.h"
#include <mbedtls/base64.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>

namespace trust {
namespace {
struct Entry {
  uint8_t key[32];
  char label[25];
};
struct Store {
  Entry slots[capacity];
} records{};
Preferences *prefs;
uint8_t updateOwner[32]{};
bool updatesEnabled;
uint32_t lastAttempt;
Entry candidate{};
mbedtls_ecp_keypair ephemeral;
String commitment, publicKey, digits;
uint32_t expires;
int randomBytes(void *, unsigned char *out, size_t size) {
  esp_fill_random(out, size);
  return 0;
}
String b64(const uint8_t *data, size_t len) {
  unsigned char out[96] = {};
  size_t written;
  if (mbedtls_base64_encode(out, sizeof(out), &written, data, len))
    return "";
  return String((char *)out);
}
bool hash(const String &s, uint8_t *digest) {
  return mbedtls_sha256_ret((const uint8_t *)s.c_str(), s.length(), digest,
                            0) == 0;
}
bool save(const Store &next) {
  if (prefs->putBytes("computers", &next, sizeof(next)) != sizeof(next))
    return false;
  records = next;
  return true;
}
bool generate() {
  uint8_t data[65];
  size_t size = 0;
  if (mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, &ephemeral, randomBytes,
                          nullptr) ||
      mbedtls_ecp_point_write_binary(&ephemeral.grp, &ephemeral.Q,
                                     MBEDTLS_ECP_PF_UNCOMPRESSED, &size, data,
                                     sizeof(data)) ||
      size != 65)
    return false;
  publicKey = b64(data, size);
  return publicKey.length() == 88;
}
// RFC 5869, fixed two-block expansion for a 32-byte key and 4 comparison bytes.
// Arduino ESP32 ships mbedTLS without MBEDTLS_HKDF_C.
bool expand(const uint8_t *salt, const uint8_t *secret, uint8_t *out) {
  const auto *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (!md)
    return false;
  const uint8_t info[] = "ORC Buddy BLE pairing v1";
  uint8_t prk[32] = {}, input[32 + sizeof(info)] = {}, second[32] = {};
  memcpy(input + 32, info, sizeof(info) - 1);
  input[sizeof(input) - 1] = 1;
  bool ok = !mbedtls_md_hmac(md, salt, 32, secret, 32, prk) &&
            !mbedtls_md_hmac(md, prk, 32, input + 32, sizeof(info), input);
  input[sizeof(input) - 1] = 2;
  if (ok && !mbedtls_md_hmac(md, prk, 32, input, sizeof(input), second)) {
    memcpy(out, input, 32);
    memcpy(out + 32, second, 4);
  } else
    ok = false;
  mbedtls_platform_zeroize(input, sizeof(input));
  mbedtls_platform_zeroize(prk, sizeof(prk));
  mbedtls_platform_zeroize(second, sizeof(second));
  return ok;
}
bool derive(const String &peer, const String &challenge) {
  uint8_t point[65], digest[32], secret[32] = {}, output[36] = {};
  size_t n = 0;
  String transcript =
      "orc-buddy-v1|" + challenge + "|" + candidate.label + "|" + peer;
  if (peer.length() != 88 || !hash(transcript, digest) ||
      b64(digest, 32) != commitment ||
      mbedtls_base64_decode(point, sizeof(point), &n,
                            (const uint8_t *)peer.c_str(), peer.length()) ||
      n != 65 || point[0] != 4 || !hash(transcript + "|" + publicKey, digest))
    return false;
  mbedtls_ecp_point q;
  mbedtls_mpi z;
  mbedtls_ecp_point_init(&q);
  mbedtls_mpi_init(&z);
  bool ok = !mbedtls_ecp_point_read_binary(&ephemeral.grp, &q, point, n) &&
            !mbedtls_ecp_check_pubkey(&ephemeral.grp, &q) &&
            !mbedtls_ecdh_compute_shared(&ephemeral.grp, &z, &q, &ephemeral.d,
                                         randomBytes, nullptr) &&
            !mbedtls_mpi_write_binary(&z, secret, sizeof(secret)) &&
            expand(digest, secret, output);
  mbedtls_ecp_point_free(&q);
  mbedtls_mpi_free(&z);
  if (ok) {
    memcpy(candidate.key, output, 32);
    uint32_t number = 0;
    for (int i = 32; i < 36; i++)
      number = number * 256 + output[i];
    char buf[7];
    snprintf(buf, sizeof(buf), "%06lu", (unsigned long)(number % 1000000));
    digits = buf;
  }
  mbedtls_platform_zeroize(secret, sizeof(secret));
  mbedtls_platform_zeroize(output, sizeof(output));
  return ok;
}
} // namespace
void begin(Preferences &store) {
  prefs = &store;
  updatesEnabled = store.isKey("otaOwner") &&
                   store.getBytesLength("otaOwner") == sizeof(updateOwner) &&
                   store.getBytes("otaOwner", updateOwner,
                                  sizeof(updateOwner)) == sizeof(updateOwner);
  lastAttempt = store.getUInt("otaAttempt", 0);
  if (store.isKey("computers")) {
    if (store.getBytesLength("computers") == sizeof(records))
      store.getBytes("computers", &records, sizeof(records));
  } else if (store.isKey("key") && store.getBytesLength("key") == 32 &&
             store.getBytes("key", records.slots[0].key, 32) == 32) {
    strcpy(records.slots[0].label, "USB computer");
  }
}
const uint8_t *keyAt(int i) {
  return i >= 0 && i < capacity && records.slots[i].label[0]
             ? records.slots[i].key
             : nullptr;
}
String nameAt(int i) {
  return keyAt(i) ? String(records.slots[i].label) : String();
}
// Only replace the legacy placeholder; a user-chosen pairing name wins.
void learnComputerName(int index, const char *name) {
  if (!name || nameAt(index) != "USB computer" || !*name || strlen(name) > 24)
    return;
  for (const char *c = name; *c; ++c)
    if (!isalnum((unsigned char)*c) && *c != ' ' && *c != '_' && *c != '-' &&
        *c != '.')
      return;
  for (int i = 0; i < capacity; ++i)
    if (nameAt(i).equalsIgnoreCase(name))
      return;
  Store next = records;
  strcpy(next.slots[index].label, name);
  save(next);
}
int freeSlot() {
  for (int i = 0; i < capacity; i++)
    if (!keyAt(i))
      return i;
  return -1;
}
bool autoUpdates(int i) {
  uint8_t id[32];
  return updatesEnabled && keyAt(i) &&
         !mbedtls_sha256_ret(keyAt(i), 32, id, 0) &&
         !memcmp(updateOwner, id, sizeof(id));
}
static bool saveOwner(const uint8_t *key) {
  uint8_t id[32]{};
  if ((key && mbedtls_sha256_ret(key, 32, id, 0)) ||
      prefs->putBytes("otaOwner", id, sizeof(id)) != sizeof(id))
    return false;
  memcpy(updateOwner, id, sizeof(id));
  updatesEnabled = key != nullptr;
  return true;
}
bool setAutoUpdates(int i, bool allow) {
  return keyAt(i) && saveOwner(allow ? keyAt(i) : nullptr);
}
uint32_t attemptedRelease() { return lastAttempt; }
bool recordAttempt(uint32_t release) {
  if (release <= lastAttempt ||
      prefs->putUInt("otaAttempt", release) != sizeof(release))
    return false;
  lastAttempt = release;
  return true;
}
bool forget(int i) {
  if (!keyAt(i))
    return false;
  if (autoUpdates(i) && !setAutoUpdates(i, false))
    return false;
  Store next = records;
  next.slots[i] = {};
  return save(next);
}
bool recover(const uint8_t *key) {
  if (updatesEnabled && !saveOwner(nullptr))
    return false;
  Store next = {};
  memcpy(next.slots[0].key, key, 32);
  strcpy(next.slots[0].label, "USB computer");
  return save(next);
}
void cancel() {
  commitment = "";
  publicKey = "";
  digits = "";
  mbedtls_ecp_keypair_free(&ephemeral);
  mbedtls_platform_zeroize(&candidate, sizeof(candidate));
}
String name() { return String(candidate.label); }
String code() { return digits; }
String process(const String &line, const String &challenge) {
  if (line.startsWith("PAIR1 ") && commitment.isEmpty() &&
      line.length() >= 52 && line.length() <= 75 && line[50] == ' ' &&
      freeSlot() >= 0) {
    String label = line.substring(51);
    if (!label.length() || label[0] == ' ' || label.endsWith(" "))
      return "DENIED";
    for (size_t i = 0; i < label.length(); ++i) {
      char c = label[i];
      if (!isalnum((unsigned char)c) && c != ' ' && c != '_' && c != '-' &&
          c != '.')
        return "DENIED";
    }
    for (int i = 0; i < capacity; i++)
      if (nameAt(i).equalsIgnoreCase(label))
        return "NAME_USED";
    label.toCharArray(candidate.label, sizeof(candidate.label));
    // Commit the host's ephemeral key before disclosing our own.
    commitment = line.substring(6, 50);
    mbedtls_ecp_keypair_init(&ephemeral);
    expires = millis() + 15000;
    if (generate())
      return "KEY " + publicKey;
  } else if (line.startsWith("OPEN1 ") && !commitment.isEmpty() &&
             digits.isEmpty() && int32_t(expires - millis()) > 0 &&
             derive(line.substring(6), challenge)) {
    mbedtls_ecp_keypair_free(&ephemeral);
    expires = millis() + 60000;
    return "COMPARE";
  }
  cancel();
  return "DENIED";
}
bool accept() {
  int i = freeSlot();
  if (i < 0 || digits.isEmpty() || int32_t(expires - millis()) <= 0)
    return false;
  Store next = records;
  next.slots[i] = candidate;
  return save(next);
}
} // namespace trust
