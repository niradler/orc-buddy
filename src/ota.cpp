#include "ota.h"
#include "board.h"
#include "release.h"
#include "trust.h"
#include <esp_ota_ops.h>
#include <mbedtls/base64.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>

// Override Arduino's early validation until the display, input and links boot.
extern "C" bool verifyRollbackLater() { return true; }

namespace ota {
namespace {
#ifdef BUDDY_BENCH
constexpr char imageTag[] = "ORC-BUDDY/" BUDDY_BOARD "/bench-v1";
#else
constexpr char imageTag[] = "ORC-BUDDY/" BUDDY_BOARD "/production-v1";
#endif
const esp_partition_t *target;
esp_ota_handle_t handle;
Link source;
size_t expected, offset, matched;
uint32_t since;
String digest;
mbedtls_sha256_context sha;
bool inProgress, restarting, promptPending, notifyPrompt;

bool signedRelease(JsonObjectConst request) {
#ifdef BUDDY_BENCH
  return false;
#else
  if (!request["release"].is<uint32_t>() ||
      !firmware::newer(request["release"], trust::attemptedRelease()) ||
      !request["signature"].is<const char *>())
    return false;
  if (!firmware::configured)
    return false;
  JsonString signature = request["signature"];
  uint8_t der[96], sig[72], sum[32];
  size_t derLength, sigLength;
  if (signature.size() > 96 || signature.size() != strlen(signature.c_str()) ||
      mbedtls_base64_decode(der, sizeof(der), &derLength,
                            (const uint8_t *)firmware::publicKey,
                            sizeof(firmware::publicKey) - 1) ||
      mbedtls_base64_decode(sig, sizeof(sig), &sigLength,
                            (const uint8_t *)signature.c_str(),
                            signature.size()))
    return false;
  char message[160];
  int n = snprintf(
      message, sizeof(message), "ORC-BUDDY-OTA-V1\n%s\n%u\n%u\n%s\n",
      board::name, request["release"].as<unsigned>(),
      request["size"].as<unsigned>(), request["sha256"].as<const char *>());
  if (n <= 0 || size_t(n) >= sizeof(message) ||
      mbedtls_sha256_ret((const uint8_t *)message, n, sum, 0))
    return false;
  mbedtls_pk_context key;
  mbedtls_pk_init(&key);
  bool valid = !mbedtls_pk_parse_public_key(&key, der, derLength) &&
               !mbedtls_pk_verify(&key, MBEDTLS_MD_SHA256, sum, sizeof(sum),
                                  sig, sigLength);
  mbedtls_pk_free(&key);
  return valid;
#endif
}

void respond(bool ok) {
  reply(source, String("{\"ack\":\"update\",\"ok\":") +
                    (ok ? "true" : "false") + ",\"offset\":" + String(offset) +
                    "}");
}

void stop(bool notify) {
  if (inProgress) {
    esp_ota_abort(handle);
    mbedtls_sha256_free(&sha);
  }
  if (notify)
    respond(false);
  target = nullptr;
  inProgress = false;
}
} // namespace

bool active() { return target != nullptr; }
bool writing() { return inProgress || restarting; }
bool accepts(Link link) { return !active() || source == link; }
String fingerprint() { return digest.substring(0, 12); }
unsigned percent() { return expected ? offset * 100 / expected : 0; }
uint32_t capacity() {
  const auto *next = esp_ota_get_next_update_partition(nullptr);
  return next ? next->size : 0;
}

static void startWrite();
bool offer(JsonObjectConst request, Link link, bool automatic) {
  const bool notify = request.containsKey("prompt_ack");
  const size_t fields = automatic ? 6 : (notify ? 5 : 4);
  if (active() || link == USB || request.size() != fields ||
      (automatic && (notify || !trust::autoUpdates(inboundComputer()))) ||
      (notify && (!request["prompt_ack"].is<bool>() ||
                  !request["prompt_ack"].as<bool>())) ||
      request["board"] != board::name || !request["size"].is<uint32_t>() ||
      !request["sha256"].is<const char *>())
    return false;
  const auto size = request["size"].as<uint32_t>();
  JsonString hash = request["sha256"];
  if (size < 256 || size > capacity() || hash.size() != 64 ||
      strspn(hash.c_str(), "0123456789abcdef") != 64)
    return false;
  if (automatic && !signedRelease(request))
    return false;
  digest = hash.c_str();
  if (digest.length() != 64)
    return false;
  source = link;
  expected = size;
  matched = offset = 0;
  since = millis();
  promptPending = !automatic;
  notifyPrompt = notify;
  target = esp_ota_get_next_update_partition(nullptr);
  if (!active())
    return false;
  if (automatic) {
    if (!trust::recordAttempt(request["release"].as<uint32_t>())) {
      target = nullptr;
      return false;
    }
    startWrite();
  }
  return true;
}

void promptDrawn() {
  if (!active() || !promptPending)
    return;
  promptPending = false;
  since = millis();
  // Distinct from the offset-zero approval. Older clients expect only that.
  if (notifyPrompt)
    reply(source, String(R"({"ack":"update_prompt","hash":")") + fingerprint() +
                      R"("})");
}

uint32_t approvalSecondsLeft(uint32_t now) {
  return promptPending ? approvalSeconds : secondsLeft(now, since);
}

void decide(bool allow) {
  if (!active() || promptPending || inProgress || restarting)
    return;
  if (!allow || !approvalSecondsLeft(millis())) {
    stop(true);
    return;
  }
  startWrite();
}

static void startWrite() {
  if (esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) {
    stop(true);
    return;
  }
  inProgress = true;
  mbedtls_sha256_init(&sha);
  if (mbedtls_sha256_starts_ret(&sha, 0)) {
    stop(true);
    return;
  }
  since = millis();
  respond(true);
}

// Only authenticated, ordered packets from the original connection arrive here.
void receive(Link link, const uint8_t *data, size_t size) {
  if (!inProgress || source != link)
    return;
  if (millis() - since >= 20000 ||
      size != std::min<size_t>(1024, expected - offset) ||
      (!offset && data[0] != 0xe9) ||
      esp_ota_write(handle, data, size) != ESP_OK ||
      mbedtls_sha256_update_ret(&sha, data, size)) {
    stop(true);
    return;
  }
  // The two CYDs use the same chip, so the ESP image header alone is
  // insufficient.
  for (size_t i = 0; i < size && matched < sizeof(imageTag); ++i)
    matched = data[i] == imageTag[matched] ? matched + 1
                                           : (data[i] == imageTag[0] ? 1 : 0);
  offset += size;
  since = millis();
  if (offset != expected) {
    if (offset % 4096 == 0)
      respond(true);
    return;
  }
  uint8_t sum[32];
  char hex[65];
  if (matched != sizeof(imageTag) || mbedtls_sha256_finish_ret(&sha, sum)) {
    stop(true);
    return;
  }
  for (size_t i = 0; i < sizeof(sum); ++i)
    snprintf(hex + 2 * i, 3, "%02x", sum[i]);
  if (digest != hex) {
    stop(true);
    return;
  }
  mbedtls_sha256_free(&sha);
  inProgress = false;
  if (esp_ota_end(handle) != ESP_OK ||
      esp_ota_set_boot_partition(target) != ESP_OK) {
    stop(true);
    return;
  }
  respond(true);
  restarting = true;
  since = millis();
}

void disconnected(Link link) {
  if (!restarting && active() && link == source)
    stop(false);
}
void poll() {
  if (restarting && millis() - since >= 750)
    ESP.restart();
  if (active() && millis() - since >= (inProgress ? 20000U : approvalMs))
    stop(true);
}
void confirmBoot(bool healthy) {
  esp_ota_img_states_t state;
  if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) ==
          ESP_OK &&
      state == ESP_OTA_IMG_PENDING_VERIFY) {
    if (!healthy || esp_ota_mark_app_valid_cancel_rollback() != ESP_OK)
      esp_ota_mark_app_invalid_rollback_and_reboot();
  }
}
} // namespace ota
