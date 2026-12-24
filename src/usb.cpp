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
uint32_t lastFragment;
Link fragmentLink;
} // namespace

void clearFragments() { fragmentBytes = 0; }

// Session authenticates and orders each piece before it reaches this buffer.
// A new start or ordinary JSON abandons any incomplete snapshot.
void receiveRadioFrame(const uint8_t *data, size_t size, Link link) {
  if (!size)
    return;
  const bool start = data[0] == 1, middle = data[0] == 2, last = data[0] == 3;
  if (!middle && !last)
    clearFragments();
  else if (!fragmentBytes || link != fragmentLink ||
           millis() - lastFragment > 5000) {
    clearFragments();
    return;
  }
  if (start || middle || last) {
    ++data;
    --size;
  }
  if (!size || size > bleChunk || ((start || middle) && size != bleChunk) ||
      size > maxLine - fragmentBytes || memchr(data, 0, size)) {
    clearFragments();
    return;
  }
  if (length)
    dropped = true;
  memcpy(writing + fragmentBytes, data, size);
  fragmentBytes += size;
  if (start || middle) {
    fragmentLink = link;
    lastFragment = millis();
    if (link == BLE && fragmentBytes % (4 * bleChunk) == 0)
      reply(link, String("{\"ack\":\"progress\",\"bytes\":") +
                      String(fragmentBytes) + "}");
    return;
  }
  writing[fragmentBytes] = 0;
  clearFragments();
  if (receiveBufferedLine(writing, link))
    std::swap(writing, visible);
}

void pollUsb() {
  if (fragmentBytes && millis() - lastFragment > 5000)
    clearFragments();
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
