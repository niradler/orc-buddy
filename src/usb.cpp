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

bool beginLinks() {
  visible = static_cast<char *>(malloc(maxLine + 1));
  return visible != nullptr;
}

const char *linkName(Link) { return "USB"; }
String stationAddress() { return ""; }
void reply(Link, const String &line) { Serial.println(line); }

void pollLinks() {
  for (int i = 0; i < 4096 && Serial.available(); i++) {
    char c = Serial.read();
    if (c == '\n') {
      if (!dropped && length) {
        writing[length] = '\0';
        if (receiveUsbLine(writing))
          std::swap(writing, visible);
      }
      dropped = false;
      length = 0;
    } else if (c == '\0' || length == maxLine) {
      dropped = true;
    } else if (!dropped && c != '\r') {
      writing[length++] = c;
    }
  }
}
