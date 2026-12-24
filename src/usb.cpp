#include "link.h"

namespace {
// Keep the visible snapshot's strings alive while parsing the next frame.
// One static buffer leaves room for the sprite in contiguous heap memory.
constexpr size_t maxLine = 64 * 1024;
char first[maxLine + 1];
char *writing = first;
char *visible;
size_t length;
bool dropped;
} // namespace

bool beginFrames() {
  visible = static_cast<char *>(malloc(maxLine + 1));
  return visible != nullptr;
}

namespace {
size_t fragmentBytes;
}

void clearFragments() { fragmentBytes = 0; }

// Every fragment reaches here only after authentication. Bytes 1 and 2
// distinguish continuation and final chunks from ordinary JSON objects.
void receiveBleFrame(const uint8_t *data, size_t size) {
  if (!size)
    return;
  const bool more = data[0] == 1;
  const bool last = data[0] == 2;
  if (last && !fragmentBytes)
    return;
  if (more || last) {
    ++data;
    --size;
  } else {
    fragmentBytes = 0;
  }
  if (!size || size > maxLine - fragmentBytes || memchr(data, 0, size)) {
    clearFragments();
    return;
  }
  if (length)
    dropped = true;
  memcpy(writing + fragmentBytes, data, size);
  fragmentBytes += size;
  if (more)
    return;
  writing[fragmentBytes] = 0;
  clearFragments();
  if (receiveBufferedLine(writing, BLE))
    std::swap(writing, visible);
}

void pollUsb() {
  for (int i = 0; i < 4096 && Serial.available(); i++) {
    char c = Serial.read();
    if (c == '\n') {
      if (!dropped && length) {
        writing[length] = '\0';
        if (receiveBufferedLine(writing, USB))
          std::swap(writing, visible);
      }
      dropped = false;
      length = 0;
    } else if (fragmentBytes || c == '\0' || length == maxLine) {
      dropped = true;
    } else if (!dropped && c != '\r') {
      writing[length++] = c;
    }
  }
}
