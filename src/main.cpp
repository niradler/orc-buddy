#include "board.h"
#include "link.h"
#include "ota.h"
#include "sound.h"
#include "touch.h"
#include "trust.h"
#include <Arduino.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <TFT_eSPI.h>
#include <esp_ota_ops.h>

namespace {
TFT_eSPI lcd;
// TFT_eSPI only supports native sprite rotation at 1 bpp. Reuse the same
// allocation for the two equal-area layouts to avoid heap fragmentation.
class DisplayCanvas : public TFT_eSprite {
public:
  using TFT_eSprite::TFT_eSprite;
  void reshape(bool wide) {
    _iwidth = _dwidth = _bitwidth = wide ? SCREEN_H : SCREEN_W;
    _iheight = _dheight = (wide ? SCREEN_W : SCREEN_H) / board::displayStrips;
    setViewport(0, 0, _dwidth, _dheight);
    setPivot(_dwidth / 2, _dheight / 2);
    setScrollRect(0, 0, _dwidth, _dheight);
  }
};
DisplayCanvas canvas(&lcd);
DynamicJsonDocument *state, *incoming;
Link active = USB;
enum Screen { Home, Inbox, Activity, Confirm };
Screen page = Home;
bool menuOpen = false;
int brightness = board::defaultBrightness;
bool sleeping = false;
bool inverted = board::defaultInverted;
enum TrustPage { Closed, List, Pair, Compare, Forget };
TrustPage trustPage = Closed;
int selectedPC = -1;
uint32_t trustSince = 0;
Preferences displayPrefs;
struct Layout {
  bool wide;
  int width() const { return wide ? 320 : 240; }
  int height() const { return wide ? 240 : 320; }
  int nav() const { return height() - 51; }
  int actions() const { return wide ? 140 : 214; }
  int half() const { return width() / 2; }
  int confirmX() const { return wide ? 122 : 99; }
  int nextX() const { return wide ? 218 : 167; }
  int prevX() const { return wide ? 115 : 98; }
  int optionX() const { return width() - 58; }
  int content() const { return width() - 40; }
  void map(int16_t &x, int16_t &y) const {
    if (wide) {
      int16_t rawX = x;
      x = y;
      y = SCREEN_W - 1 - rawX;
    }
  }
} layout{false};

struct MenuButton {
  int x, y, width;
  bool contains(int px, int py) const {
    return px >= x && px < x + width && py >= y && py < y + 41;
  }
};

// Drawing and touch dispatch use the same rectangles after every rotation.
struct SettingsLayout {
  MenuButton back, rotate, invert, dimmer, brighter, sleep, pairing;
};
SettingsLayout settingsLayout() {
  const int w = layout.width(), bottom = layout.nav();
  const int step = layout.wide ? 45 : 66;
  const int split = layout.half() - 13;
  return {{10, 6, 72},
          {10, bottom - 3 * step, w - 20},
          {10, bottom - 2 * step, w - 20},
          {10, bottom - step, 48},
          {w - 58, bottom - step, 48},
          {10, bottom, split},
          {layout.half() + 3, bottom, split}};
}
// The small sprite stores palette indices. Full-color targets draw RGB565
// directly.
constexpr uint16_t palette[] = {0x0863, 0x1106, 0xc65b, 0xffff, 0x4f79, 0x655f,
                                0xfe0a, 0xfb70, 0x0063, 0x1148, 0x84b6, 0x21cc,
                                0x3aaf, 0x222a, 0x426a, 0x0000};
constexpr uint16_t colorAt(int index) {
  return board::colorDepth == 4 ? index : palette[index];
}
constexpr uint16_t bg = colorAt(0), panel = colorAt(1), dim = colorAt(2),
                   white = colorAt(3), mint = colorAt(4), blue = colorAt(5),
                   amber = colorAt(6), red = colorAt(7), ink = colorAt(8),
                   shadow = colorAt(9), rim = colorAt(10), visor = colorAt(11),
                   reflection = colorAt(12), wideDivider = colorAt(13),
                   divider = colorAt(14), glow = 15;
uint16_t shadeOf(uint16_t accent, int alpha) {
  if (board::colorDepth != 4)
    return canvas.alphaBlend(alpha, accent, bg);
  if (alpha < 16)
    return bg;
  if (alpha < 48)
    return panel;
  return alpha < 85 ? glow : accent;
}
void orient(bool wide) {
  layout.wide = wide;
  lcd.setRotation(wide ? 1 : 0);
  canvas.reshape(wide);
}

bool beginDisplay() {
  canvas.setColorDepth(board::colorDepth);
  if (!canvas.createSprite(SCREEN_W, SCREEN_H / board::displayStrips))
    return false;
  if (board::colorDepth == 4)
    canvas.createPalette(palette);
  orient(displayPrefs.getBool("wide", false));
  return true;
}
int item = 0, choice = 0, notice = 0;
uint32_t frameTime, received, drawn, pressed, toastAt, lastTap;
bool connected = false, muted = true, down = false, waiting = false,
     dirty = true, hasTouch = false;
String toast, decision, selected, requestCopy, pendingCommand, pendingId;
uint32_t actionSeq = 0, lastResultMs = 0;
bool uncertain = false;
// Keep submitted inbox actions locked until ORC stops offering them, even if
// their result arrives before the next feed update or the link drops.
String submitted[20];
bool submittedAlready(const String &id) {
  if (id.isEmpty())
    return false;
  for (const auto &entry : submitted)
    if (entry == id)
      return true;
  return false;
}
int16_t startX, startY;
JsonArray tasks() { return (*state)["needs_you"].as<JsonArray>(); }
JsonArray news() { return (*state)["recent"].as<JsonArray>(); }
// The 16px bitmap face has one-pixel stems. Reserve the second stroke
// in both text layout and the approval visibility checks.
constexpr int bodyFont = 3;
int textWidth(const String &s, int font) {
  if (font == bodyFont) {
    canvas.setFreeFont(&FreeSansBold9pt7b);
    int width = canvas.textWidth(s, 1);
    canvas.setTextFont(2);
    return width;
  }
  return canvas.textWidth(s, font) + (font == 2 ? 1 : 0);
}
void text(String s, int x, int y, uint16_t color = white, int font = 2,
          uint8_t align = MC_DATUM) {
  canvas.setTextDatum(align);
  canvas.setTextColor(color);
  if (font == bodyFont) {
    canvas.setFreeFont(&FreeSansBold9pt7b);
    canvas.drawString(s, x, y, 1);
    canvas.setTextFont(2);
    return;
  }
  canvas.drawString(s, x, y, font);
  if (font == 2)
    canvas.drawString(s, x + (align == MR_DATUM ? -1 : 1), y, font);
}
void box(int x, int y, int w, int h, uint16_t color, int radius = 10) {
  canvas.fillRoundRect(x, y, w, h, radius, color);
}
void button(String label, int x, int y, int w, uint16_t color = panel) {
  box(x, y, w, 41, color);
  canvas.setFreeFont(&FreeSansBold9pt7b);
  text(label, x + w / 2, y + 20, color == panel ? white : ink,
       textWidth(label, 1) <= w - 10 ? 1 : 2);
  canvas.setTextFont(2);
}
void message(String s) {
  toast = s;
  toastAt = millis();
  dirty = true;
}
String compact(long n) {
  if (n >= 1000000)
    return String(n / 1000000.f, 1) + "M";
  if (n >= 1000)
    return String(n / 1000.f, 1) + "k";
  return String(n);
}
bool printable(String s) {
  for (char c : s)
    if (c < 32 || c > 126)
      return false;
  return true;
}
String fit(String s, int width, int font = 2) {
  if (textWidth(s, font) <= width)
    return s;
  while (s.length() && textWidth(s + "...", font) > width)
    s.remove(s.length() - 1);
  return s + "...";
}
bool wrap(String s, int y, int lines, uint16_t color = white,
          int *remaining = nullptr) {
  if (remaining)
    *remaining = 0;
  bool valid = printable(s);
  for (int row = 0; row < lines && s.length(); row++) {
    int count = 0, space = 0;
    while (count < int(s.length()) &&
           textWidth(s.substring(0, count + 1), bodyFont) <= layout.content()) {
      if (s[count] == ' ')
        space = count + 1;
      count++;
    }
    if (count < int(s.length()) && space)
      count = space;
    if (!count)
      return false;
    if (row == lines - 1 && count < int(s.length())) {
      if (remaining) {
        text(s.substring(0, count), 20, y, color, bodyFont, ML_DATUM);
        *remaining = s.length() - count;
        return false;
      }
      text(fit(s, layout.content(), bodyFont), 20, y, color, bodyFont,
           ML_DATUM);
      return false;
    }
    text(s.substring(0, count), 20, y, color, bodyFont, ML_DATUM);
    s.remove(0, count);
    y += 19;
  }
  return valid && s.isEmpty();
}
void sparkle(int x, int y, int size, uint16_t color) {
  for (int i = -size; i <= size; i++) {
    int w = 1 + (size - abs(i)) * (size - abs(i)) / (size * 3);
    canvas.drawFastHLine(x - w, y + i, w * 2 + 1, color);
  }
}
// TFT_eSPI anti-aliasing mixes RGB values, which are invalid palette indices.
void stroke(int x, int y, int endX, int endY, int width, uint16_t color) {
  if (board::colorDepth != 4) {
    canvas.drawWideLine(x, y, endX, endY, width, color);
    return;
  }
  for (int i = -width / 2; i < width / 2; ++i)
    canvas.drawLine(x + i, y, endX + i, endY, color);
}
void face(String mood, uint16_t accent) {
  if (board::colorDepth == 4)
    canvas.setPaletteColor(glow,
                           canvas.alphaBlend(62, palette[accent], palette[bg]));
  const int cx = layout.wide ? 90 : 120;
  const int orbit = layout.wide ? 79 : 97;
  float t = frameTime / 560.f;
  int y = 96 + int(4 * sin(t));
  int look = mood == "busy" ? int(6 * sin(2 * t)) : 0;
  bool blink = (frameTime % 3600) < 145;
  for (int r = 61; r > 28; r -= 2)
    canvas.fillEllipse(cx, 96, orbit - 55 + r, r,
                       shadeOf(accent, (61 - r) * 2));
  for (int i = 0; i < 36; i++) {
    float a = i * PI / 18;
    int radius = i % 3 ? 2 : 4;
    uint16_t shade = shadeOf(accent, 45 + int(40 * (1 + cos(a * 2 - t))));
    canvas.drawLine(cx + int(orbit * cos(a)), 96 + int(57 * sin(a)),
                    cx + int((orbit + radius) * cos(a)),
                    96 + int((57 + radius) * sin(a)), shade);
  }
  for (int i = 0; i < 6; i++) {
    float a = t * .48f + i * PI / 3;
    canvas.fillCircle(cx + int((orbit - 12) * cos(a)), 96 + int(53 * sin(a)),
                      i % 2 ? 2 : 1, i % 2 ? accent : dim);
  }
  sparkle(cx - orbit + 8, y - 30, 4 + int(2 * cos(t)), accent);
  sparkle(cx + orbit - 10, y + 22, 5, white);
  canvas.fillEllipse(cx, 150, 40 + int(4 * sin(t)), 4, shadow);
  stroke(cx, y - 34, cx + 8, y - 49, 4, dim);
  canvas.fillCircle(cx + 8, y - 49, 6, accent);
  canvas.fillCircle(cx + 6, y - 51, 2, white);
  box(cx - 68, y - 14, 136, 30, accent, 9);
  box(cx - 60, y - 37, 120, 77, rim, 29);
  box(cx - 60, y - 39, 120, 74, white, 29);
  box(cx - 52, y - 30, 104, 58, visor, 23);
  box(cx - 50, y - 28, 100, 54, ink, 22);
  for (int x : {cx - 21, cx + 21}) {
    if (blink || !connected)
      box(x - 9, y, 18, 4, accent, 2);
    else if (mood == "celebrate") {
      stroke(x - 8, y, x, y - 8, 4, accent);
      stroke(x, y - 8, x + 8, y, 4, accent);
    } else {
      box(x - 6 + look, y - 14, 13, 23, accent, 6);
      canvas.fillCircle(x - 2 + look, y - 9, 2, white);
    }
    canvas.drawFastHLine(x - 7, y + 13, 14, reflection);
  }
  if (mood == "attention")
    canvas.drawCircle(cx, y + 9, 4, accent);
  else if (mood == "error")
    canvas.drawFastHLine(cx - 6, y + 10, 13, red);
  else
    for (int i = -6; i <= 6; i++)
      canvas.fillCircle(cx + i, y + 11 - i * i / 10, 1, accent);
}
void home() {
  String mood = connected ? (*state)["mood"].as<String>() : "offline";
  uint16_t accent = mood == "attention" ? amber
                    : mood == "error"   ? red
                    : mood == "busy"    ? blue
                                        : mint;
  face(mood, accent);
  String label = !connected            ? "Standing by"
                 : mood == "attention" ? "Needs you"
                 : mood == "busy"      ? "Working"
                 : mood == "celebrate" ? "All done!"
                 : mood == "error"     ? "Check ORC"
                                       : "All clear";
  canvas.setFreeFont(&FreeSansBold12pt7b);
  text(label, layout.wide ? 90 : 120, layout.wide ? 168 : 174, accent, 1);
  canvas.setTextFont(2);
  if (!connected) {
    if (layout.wide) {
      box(182, 48, 128, 117, panel);
      text("Start the", 246, 72, dim);
      text("ORC bridge", 246, 94, mint);
      text(board::concurrentRadios ? "USB / BLE / WiFi"
           : bluetoothActive()     ? "USB / BLE"
                                   : "USB / WiFi",
           246, 132, white);
      String ip = stationAddress();
      text(ip.length() ? ip : "Waiting for live data", 160, 210, dim);
      return;
    }
    text("Start the ORC bridge", 120, 213);
    text(board::concurrentRadios ? "USB   /   Bluetooth   /   WiFi"
         : bluetoothActive()     ? "USB   /   Bluetooth"
                                 : "USB   /   WiFi",
         120, 236, dim);
    String ip = stationAddress();
    text(ip.length() ? ip : "Waiting for live data", 120, 280, dim);
    return;
  }
  if (layout.wide)
    box(174, 42, 140, 136, panel);
  else
    box(4, 198, 232, 60, panel);
  auto stats = (*state)["sessions"];
  String values[] = {compact(stats["total"] | 0), compact(stats["working"] | 0),
                     (*state)["tokens_today"].isNull()
                         ? "--"
                         : compact((*state)["tokens_today"] | 0L)};
  const char *labels[] = {"Sessions", "Active", "Tokens"};
  for (int i = 0; i < 3; i++) {
    if (layout.wide) {
      int y = 65 + i * 45;
      if (i)
        canvas.drawFastHLine(192, y - 23, 108, wideDivider);
      int available = 125 - textWidth(values[i], 2);
      text(labels[i], 181, y, dim,
           textWidth(labels[i], bodyFont) <= available ? bodyFont : 2,
           ML_DATUM);
      text(values[i], 308, y, white,
           textWidth(values[i], 4) <= 124 - textWidth(labels[i], bodyFont) ? 4
                                                                           : 2,
           MR_DATUM);
      continue;
    }
    const int centers[] = {49, 127, 198};
    int x = centers[i];
    if (i)
      canvas.drawFastVLine(i == 1 ? 94 : 160, 211, 34, divider);
    text(values[i], x, 216, white, textWidth(values[i], 4) > 70 ? 2 : 4);
    text(labels[i], x, 241, dim, bodyFont);
  }
  button("Inbox  " + String(tasks().size()), 10, layout.nav(),
         layout.half() - 13, tasks().size() ? amber : panel);
  button("Feed  " + compact((*state)["unread"] | 0), layout.half() + 3,
         layout.nav(), layout.half() - 13);
}
bool safe = false;
int reviewOffset = 0, nextOffset = 0;
void restartReview() {
  safe = false;
  reviewOffset = nextOffset = 0;
}
void details() {
  bool feed = page == Activity;
  int total = feed ? news().size() : tasks().size();
  int index = feed ? notice : item;
  int top = layout.wide ? 36 : 75;
  int action = layout.actions(), nav = layout.nav(), half = layout.half();
  int titleY = top + 17, promptY = top + 40;
  String position = total ? String(index + 1) + " / " + String(total) : "0";
  if (layout.wide) {
    text((feed ? String("Feed  ") : String("Inbox  ")) + position, 155, 17,
         white);
  } else {
    text(feed ? "Activity" : "Inbox", 12, 52, white, 4, ML_DATUM);
    text(position, 224, 52, dim, 2, MR_DATUM);
  }
  box(10, top, layout.width() - 20, action - top - 8, panel);
  safe = false;
  nextOffset = 0;
  if (!total)
    text(feed ? "No recent updates" : "You're caught up", half,
         (top + action) / 2, mint);
  else if (feed) {
    auto n = news()[notice];
    text(n["unread"].as<bool>() ? "UNREAD" : "READ", 20, titleY, mint, bodyFont,
         ML_DATUM);
    wrap(n["line"].as<String>(), promptY, layout.wide ? 3 : 4);
    if (n["unread"])
      button("Mark read", 10, action, layout.width() - 20, mint);
  } else {
    auto r = tasks()[item];
    String project = r["project"] | "ORC";
    String title = r["title"] | "";
    String prompt = r["hint"] | "";
    String header = project + " / " + title;
    text(fit(header, layout.content(), bodyFont), 20, titleY, amber, bodyFont,
         ML_DATUM);
    bool eligible = r["actionable"].as<bool>() && printable(header) &&
                    printable(prompt) && !prompt.isEmpty() &&
                    textWidth(header, bodyFont) <= layout.content() &&
                    !submittedAlready(r["id"].as<String>());
    int remaining = 0;
    safe = wrap(prompt.substring(reviewOffset), promptY, layout.wide ? 3 : 5,
                white, eligible ? &remaining : nullptr) &&
           eligible;
    if (eligible && remaining > 0)
      nextOffset = prompt.length() - remaining;
    bool approval = r["kind"] == "approval";
    String option = r["choices"][choice] | "";
    if (!approval &&
        (!printable(option) || textWidth(option, 2) > layout.optionX() - 30 ||
         option.isEmpty()))
      safe = false;
    if (page == Confirm && safe) {
      button("Cancel", 10, action, layout.confirmX() - 16);
      button(decision == "deny" ? "Hold to deny"
             : approval         ? "Hold to allow"
                                : "Hold to send",
             layout.confirmX(), action, layout.width() - layout.confirmX() - 10,
             decision == "deny" ? red : mint);
      text(fit(approval ? "Check the request above" : option,
               layout.width() - 26),
           half, nav + 20, white);
      if (down && startX >= layout.confirmX() && startY >= action &&
          startY < action + 41)
        box(layout.confirmX(), action + 43,
            int(min(850U, frameTime - pressed) *
                (layout.width() - layout.confirmX() - 10) / 850),
            3, white, 1);
      return;
    }
    if (nextOffset > reviewOffset)
      button("Read more  >", 10, action, layout.width() - 20, mint);
    else if (!safe)
      text("Review in ORC", half, action + 20, amber, bodyFont);
    else if (approval) {
      button("Deny", 10, action, half - 13, red);
      button("Allow", half + 3, action, half - 13, mint);
    } else {
      button(option, 10, action, layout.optionX() - 16, mint);
      button(">", layout.optionX(), action, 48);
    }
  }
  button("Home", 10, nav, layout.prevX() - 16);
  if (total > 1) {
    button("Prev", layout.prevX(), nav, layout.nextX() - layout.prevX() - 6);
    button("Next", layout.nextX(), nav, layout.width() - layout.nextX() - 10);
  }
}
void trustScreen(TrustPage next) {
  menuOpen = false;
  trustPage = next;
  trustSince = millis();
  dirty = true;
  down = false;
  toast = "";
  page = Home;
  requestCopy = "";
  restartReview();
}
void clearFeed() {
  connected = false;
  state->clear();
  page = Home;
  dirty = true;
}
void drawTrust() {
  int half = layout.half(), w = layout.width(), y = layout.nav();
  text(trustPage == List ? "ORC  /  PAIRING" : "ORC", 12, 17, mint, 2,
       ML_DATUM);
  if (trustPage == List && !board::concurrentRadios && bluetoothActive() &&
      networkSaved()) {
    box(w - 104, 2, 94, 29, blue, 6);
    text("Use Wi-Fi", w - 57, 17, white);
  }
  if (trustPage == List) {
    text("Trusted computers", half, 46, white, 4);
    int step = layout.wide ? 30 : 44;
    for (int i = 0; i < trust::capacity; i++) {
      String label = trust::nameAt(i);
      int top = 65 + i * step;
      box(10, top, w - 20, step - 4, panel);
      if (label.length()) {
        text(fit(label, w - 67, bodyFont), 20, top + step / 2 - 2,
             connectedComputer() == i ? mint : white, bodyFont, ML_DATUM);
        text(">", w - 26, top + step / 2 - 2, dim);
      } else
        text("Available", 20, top + step / 2 - 2, dim, bodyFont, ML_DATUM);
    }
    button("Back", 10, y, half - 13);
    button(!bluetoothActive()      ? "Use BLE"
           : trust::freeSlot() < 0 ? "Full"
                                   : "Add PC",
           half + 3, y, half - 13,
           bluetoothActive() && trust::freeSlot() < 0 ? panel : mint);
    return;
  }
  int mid = y / 2 + 8;
  if (trustPage == Pair) {
    text("Ready to pair", half, mid - 48, white, 4);
    text("On your computer, run", half, mid - 12, dim);
    box(10, mid + 6, w - 20, 36, panel);
    text("radio.py --pair-ble", half, mid + 24, mint);
    text("Keep Buddy nearby", half, mid + 59, dim);
    button("Cancel", 10, y, w - 20);
    return;
  }
  bool compare = trustPage == Compare;
  text(compare ? "Match the code" : "Forget computer?", half, mid - 49, white,
       4);
  String label = compare ? trust::name() : trust::nameAt(selectedPC);
  text(fit(label, w - 18), half, mid - 18, white);
  box(10, mid + 1, w - 20, 43, panel);
  if (compare) {
    String code = trust::code();
    text(code.substring(0, 3) + "  " + code.substring(3), half, mid + 22, mint,
         4);
  } else
    text("Access will be revoked", half, mid + 22, red);
  text(compare ? "Only allow a matching code" : "Pair again to reconnect", half,
       mid + 62, dim);
  button(compare ? "Deny" : "Cancel", 10, y, half - 13);
  button(compare ? "Hold: allow" : "Hold: forget", half + 3, y, half - 13,
         compare ? mint : red);
  if (down && startX >= half + 3 && startY >= y)
    box(half + 3, y + 43,
        int(min(900U, frameTime - pressed) * (half - 13) / 900), 3, white, 1);
}
void trustTap(int x, int y, uint32_t duration) {
  int half = layout.half(), nav = layout.nav();
  if (trustPage == List && !board::concurrentRadios && bluetoothActive() &&
      networkSaved() && x >= layout.width() - 104 && x < layout.width() - 10 &&
      y >= 2 && y < 31) {
    if (!switchRadio())
      message("Switch failed");
    return;
  }
  if (trustPage == List && y >= 65 && y < nav) {
    int step = layout.wide ? 30 : 44;
    int i = (y - 65) / step;
    if (x >= 10 && x < layout.width() - 10 && (y - 65) % step < step - 4 &&
        trust::keyAt(i)) {
      selectedPC = i;
      trustScreen(Forget);
    }
    return;
  }
  if (y < nav || y >= nav + 41 || x < 10 || x >= layout.width() - 10)
    return;
  if (trustPage == List) {
    if (x < half - 3) {
      trustScreen(Closed);
      menuOpen = true;
    } else if (x >= half + 3 && !bluetoothActive()) {
      switchRadio();
    } else if (x >= half + 3 && trust::freeSlot() >= 0) {
      openPairing();
      clearFeed();
      trustScreen(Pair);
    }
    return;
  }
  bool right = x >= half + 3;
  if (trustPage == Pair || !right) {
    if (trustPage != Forget)
      decidePairing(false);
    trustScreen(List);
    return;
  }
  if (duration < 900 || millis() - trustSince < 1000)
    return;
  if (trustPage == Compare) {
    bool ok = decidePairing(true);
    trustScreen(Closed);
    message(ok ? "Computer trusted" : "Pairing failed");
  } else if (trustPage == Forget) {
    bool current = selectedPC == connectedComputer();
    bool ok = revokeComputer(selectedPC);
    if (current && ok)
      clearFeed();
    trustScreen(Closed);
    message(ok ? "Access revoked" : "Could not revoke");
  }
}
void drawSettings() {
  const auto m = settingsLayout();
  const int w = layout.width(), mid = layout.half();
  auto action = [](const MenuButton &b, const char *label) {
    button(label, b.x, b.y, b.width);
  };
  auto setting = [](const MenuButton &b, const char *label, const char *value) {
    box(b.x, b.y, b.width, 41, panel);
    text(label, b.x + 12, b.y + 20, white, bodyFont, ML_DATUM);
    text(value, b.x + b.width - 12, b.y + 20, mint, bodyFont, MR_DATUM);
  };
  action(m.back, "Back");
  text("Settings", w - 12, 26, white, 4, MR_DATUM);
  setting(m.rotate, "Rotate", layout.wide ? "Landscape" : "Portrait");
  setting(m.invert, "Invert colors", inverted ? "On" : "Off");
  action(m.dimmer, "-");
  action(m.brighter, "+");
  text("Brightness", mid, m.dimmer.y + 10, dim);
  text(String(brightness) + "%", mid, m.dimmer.y + 30, mint, bodyFont);
  action(m.sleep, "Sleep");
  action(m.pairing, "Pairing");
}

void drawDashboard() {
  box(5, 3, 56, 28, panel, 7);
  text("ORC", 10, 17, white, 2, ML_DATUM);
  for (int y : {11, 16, 21})
    canvas.fillRect(41, y, 14, 2, mint);
  bool compactBar = layout.wide && page != Home;
  if (!compactBar) {
    canvas.fillCircle(70, 17, 3, connected ? mint : dim);
    text(connected ? linkName(active) : "Offline", 97, 17, dim);
  }
#ifdef BUDDY_BATTERY
  float voltage = analogReadMilliVolts(PIN_BAT_ADC) * 0.002f;
  if (voltage > 3 && voltage < 4.35)
    text(String(voltage, 2) + "V", layout.width() - 90, 17, dim);
#endif
  if (sound::ready)
    text(muted ? "Muted" : "Sound", layout.width() - 11, 17, muted ? dim : mint,
         2, MR_DATUM);
  if (page == Home)
    home();
  else
    details();
  if (waiting) {
    int y = layout.height() / 2;
    box(layout.half() - 109, y - 35, 218, 70, panel);
    text(frameTime - lastTap < 2500 ? "Sending..." : "Waiting for ORC",
         layout.half(), y - 12, mint, 4);
    text("No need to tap again", layout.half(), y + 14, white);
    box(layout.half() - 88 + int((frameTime - lastTap) / 10 % 135), y + 27, 42,
        3, mint, 1);
  } else if (toast.length()) {
    if (frameTime - toastAt < 2000) {
      box(layout.half() - 104, layout.height() / 2 - 25, 208, 50, blue);
      text(toast, layout.half(), layout.height() / 2, ink);
    } else
      toast = "";
  }
}
// Render the same frame at each vertical offset. CYD reuses one quarter of
// the framebuffer so both 64 KiB input buffers can coexist with Bluetooth.
#ifdef BUDDY_BENCH
int panelMatches;
bool checkPanel;
#endif
void drawUpdate() {
  const int half = layout.half(), nav = layout.nav();
  text("Firmware update", half, 28, white, 4);
  text(board::name, half, 61, mint, bodyFont);
  if (ota::writing()) {
    text(String(ota::percent()) + "%", half, nav / 2 + 20, mint, 4);
    text("Keep power connected", half, nav, white);
    return;
  }
  text("Match on computer", half, nav / 2 + 2, dim);
  text(ota::fingerprint(), half, nav / 2 + 36, white, 4);
  button("Cancel", 10, nav, half - 13);
  button("Hold: install", half + 3, nav, half - 13, mint);
}

void draw() {
  frameTime = millis();
  const int rows = layout.height() / board::displayStrips;
  for (int top = 0; top < layout.height(); top += rows) {
    canvas.setViewport(0, 0, layout.width(), rows);
    canvas.fillSprite(bg);
    canvas.setViewport(0, -top, layout.width(), layout.height());
    if (ota::active())
      drawUpdate();
    else if (menuOpen)
      drawSettings();
    else if (trustPage != Closed)
      drawTrust();
    else
      drawDashboard();
    canvas.pushSprite(0, top);
#ifdef BUDDY_BENCH
    if (checkPanel) {
      for (int y = 8; y < layout.height(); y += 16)
        if (y >= top && y < top + rows)
          for (int x = 8; x < layout.width(); x += 16)
            if (lcd.readPixel(x, y) == canvas.readPixel(x, y))
              ++panelMatches;
    }
#endif
  }
  drawn = millis();
  dirty = false;
}
void sendCommand(String cmd, String id) {
  StaticJsonDocument<1024> doc;
  if (waiting || (uncertain && pendingId == id))
    return;
  if (cmd != "read") {
    if (submittedAlready(id))
      return;
    for (auto &entry : submitted) {
      if (entry.isEmpty()) {
        entry = id;
        break;
      }
    }
  }
  pendingCommand = cmd;
  pendingId = id;
  uncertain = false;
  if (!++actionSeq)
    ++actionSeq;
  doc["seq"] = actionSeq;
  doc["cmd"] = cmd;
  doc["id"] = id;
  if (cmd != "read" && tasks()[item]["version"].is<unsigned>())
    doc["version"] = tasks()[item]["version"];
  if (cmd == "respond")
    doc["decision"] = decision;
  if (cmd == "answer")
    doc["choice"] = selected;
  String out;
  serializeJson(doc, out);
  waiting = true;
  lastTap = millis();
  page = Home;
  toast = "";
  draw();
  reply(active, out);
}
bool setInverted(bool value) {
  if (inverted == value)
    return true;
  if (!displayPrefs.putBool("inverted", value))
    return false;
  inverted = value;
  lcd.invertDisplay(value);
  return true;
}
void backlight() { ledcWrite(0, sleeping ? 0 : (brightness * 255 + 50) / 100); }
bool setBrightness(int value) {
  if (value < 1 || value > 100)
    return false;
  if (brightness == value)
    return true;
  if (!displayPrefs.putUChar("brightness", value))
    return false;
  brightness = value;
  backlight();
  dirty = true;
  return true;
}
void rotateDisplay(bool wide) {
  if (wide == layout.wide)
    return;
  orient(wide);
  displayPrefs.putBool("wide", wide);
  if (page == Confirm)
    page = Inbox;
  restartReview();
  requestCopy = "";
  down = false;

  dirty = true;
}
void setSleeping(bool value) {
  sleeping = value;
  if (value) {
    menuOpen = false;
    page = Home;
    requestCopy = "";
    safe = false;
    down = false;
  }
  dirty = true;
  backlight();
}
void settingsTap(int x, int y) {
  const auto m = settingsLayout();
  if (m.back.contains(x, y)) {
    menuOpen = false;
  } else if (m.rotate.contains(x, y)) {
    rotateDisplay(!layout.wide);
  } else if (m.invert.contains(x, y)) {
    if (!setInverted(!inverted)) {
      menuOpen = false;
      message("Save failed");
    }
  } else if (m.dimmer.contains(x, y) || m.brighter.contains(x, y)) {
    int next = brightness + (m.dimmer.contains(x, y) ? -10 : 10);
    if (!setBrightness(constrain(next, 1, 100))) {
      menuOpen = false;
      message("Save failed");
    }
  } else if (m.sleep.contains(x, y)) {
    setSleeping(true);
  } else if (m.pairing.contains(x, y)) {
    trustScreen(List);
  }
}
bool control(JsonObjectConst d) {
  const char *field = d["field"] | "";
  auto v = d["value"];
  if (d.size() != 3 || !d.containsKey("value"))
    return false;
  if (!strcmp(field, "volume") && v.is<int>()) {
    if (!sound::setVolume(v.as<int>()))
      return false;
    displayPrefs.putUChar("volume", sound::volume);
    return true;
  }
  if (sound::ready && !strcmp(field, "mute") && v.is<bool>()) {
    muted = v.as<bool>();
    dirty = true;
    return true;
  }
  if (!strcmp(field, "chime") && v == true && v.is<bool>() && sound::ready &&
      !muted && sound::volume) {
    return sound::chime();
  }
  if (!strcmp(field, "brightness") && v.is<int>())
    return setBrightness(v.as<int>());
  if (!strcmp(field, "sleep") && v.is<bool>()) {
    setSleeping(v.as<bool>());
    return true;
  }
  if (!strcmp(field, "inverted") && v.is<bool>())
    return setInverted(v.as<bool>());
  if (!strcmp(field, "orientation") && (v == "landscape" || v == "portrait")) {
    bool wide = v == "landscape";
    rotateDisplay(wide);
    return layout.wide == wide;
  }
  return false;
}
void tap(int x, int y, uint32_t duration) {
  dirty = true;
  if (ota::active()) {
    int half = layout.half(), nav = layout.nav();
    if (!ota::writing() && y >= nav && y < nav + 41 && x >= 10 &&
        x < layout.width() - 10) {
      if (x < half - 3)
        ota::decide(false);
      else if (x >= half + 3 && duration >= 1000 &&
               millis() - trustSince >= 1200)
        ota::decide(true);
    }
    return;
  }
  if (menuOpen) {
    settingsTap(x, y);
    return;
  }
  if (trustPage != Closed) {
    trustTap(x, y, duration);
    return;
  }
  if (y < 34 && x < 64) {
    if (waiting)
      return;
    if (page == Confirm)
      page = Inbox;
    restartReview();
    requestCopy = "";
    menuOpen = true;
    return;
  }
  const int action = layout.actions(), nav = layout.nav();
  bool onAction = y >= action && y < action + 41;
  if (sound::ready && y < 35 && x >= layout.width() - 60) {
    muted = !muted;
    if (!muted)
      sound::chime();
    return;
  }
  if (!connected || waiting || millis() - received > 30000 || toast.length())
    return;
  if (uncertain && page != Home && onAction &&
      (page == Activity ? news()[notice]["id"] : tasks()[item]["id"]) ==
          pendingId) {
    message("Verify in ORC");
    return;
  }
  if (page == Home) {
    if (y >= nav && y < nav + 41) {
      page = x < layout.half() ? Inbox : Activity;
      restartReview();
      item = notice = choice = 0;
    }
    return;
  }
  if (page == Confirm) {
    if (onAction && x >= layout.confirmX() && duration >= 850 && safe) {
      String current;
      serializeJson(tasks()[item], current);
      if (current == requestCopy)
        sendCommand(tasks()[item]["kind"] == "approval" ? "respond" : "answer",
                    tasks()[item]["id"].as<String>());
      else
        page = Home;
    } else if (x < layout.confirmX() || !onAction)
      page = Inbox;
    else
      message("Hold for 1 second");
    return;
  }
  bool feed = page == Activity;
  int count = feed ? news().size() : tasks().size();
  if (y >= nav && y < nav + 41) {
    if (x < layout.prevX() - 5)
      page = Home;
    else if (count > 1) {
      int &i = feed ? notice : item;
      i = (i + (x >= layout.nextX() ? 1 : count - 1)) % count;
      choice = 0;
      restartReview();
    }
  } else if (onAction && count) {
    if (feed) {
      if (news()[notice]["unread"])
        sendCommand("read", news()[notice]["id"].as<String>());
    } else if (nextOffset > reviewOffset) {
      reviewOffset = nextOffset;
      nextOffset = 0;
    } else if (safe) {
      auto r = tasks()[item];
      bool approval = r["kind"] == "approval";
      if (!approval && x >= layout.optionX()) {
        choice = (choice + 1) % r["choices"].size();
        return;
      }
      if (approval && x > layout.half() - 4 && x < layout.half() + 3)
        return;
      decision = approval ? (x < layout.half() ? "deny" : "approve") : "answer";
      selected = r["choices"][choice] | "";
      requestCopy = "";
      serializeJson(r, requestCopy);
      page = Confirm;
    }
  }
}
} // namespace
void linkEnded(Link link) {
  if (connected && active == link) {
    clearFeed();
    down = false;
    safe = false;
    requestCopy = "";
  }
}
static void handleMessage(Link link) {
  auto d = incoming->as<JsonObjectConst>();
  if (d["cmd"] == "update") {
    if (page == Home && !connected && !sleeping && !menuOpen && !waiting &&
        !down && trustPage == Closed && ota::offer(d, link)) {
      trustSince = millis();
      dirty = true;
    } else {
      reply(link, R"({"ack":"update","ok":false})");
    }
    return;
  }
  if (ota::active() && d["cmd"] != "status"
#ifdef BUDDY_BENCH
      && d["cmd"] != "tap" && d["cmd"] != "panel"
#endif
  )
    return;
  if (link == USB && d["cmd"] == "pair") {
    if (pairDevice(d)) {
      Serial.println("{\"ack\":\"pair\",\"ok\":true}");
      Serial.flush();
      delay(200);
      ESP.restart();
      return;
    }
    Serial.println("{\"ack\":\"pair\",\"ok\":false}");
    return;
  }
  if (d["cmd"] == "control") {
    bool ok = trustPage == Closed && control(d);
    reply(link, ok ? R"({"ack":"control","ok":true})"
                   : R"({"ack":"control","ok":false})");
    return;
  }
  if (d["cmd"] == "network") {
    bool ok = link == BLE && d.size() == 3 && configureNetwork(d);
    reply(link, ok ? R"({"ack":"network","ok":true})"
                   : R"({"ack":"network","ok":false})");
    incoming->clear();
    if (ok) {
      delay(450);
      ESP.restart();
    }
    return;
  }
  if (d["cmd"] == "status") {
    StaticJsonDocument<1024> s;
    s["ack"] = "status";
    if (link == USB && d["probe"].is<uint32_t>())
      s["probe"] = d["probe"].as<uint32_t>();
    s["ok"] = true;
    s["board"] = board::name;
    s["ota_size"] = ota::capacity();
    s["app_slot"] = esp_ota_get_running_partition()->label;
    s["updating"] = ota::active();
    s["inverted"] = inverted;
    s["wireless"] = true;
    s["wifi"] = true;
    s["ble_active"] = bluetoothActive();
    s["wifi_saved"] = networkSaved();
    s["concurrent_radios"] = board::concurrentRadios;
#ifndef BOARD_HAS_PSRAM
    s["ble_chunk"] = bleChunk;
#endif
    s["touch"] = hasTouch;
    s["audio"] = sound::ready;
    s["muted"] = muted;
    s["volume"] = sound::volume;
    s["brightness"] = brightness;
    s["sleeping"] = sleeping;
#ifdef BUDDY_BATTERY
    int mv = 0;
    for (int i = 0; i < 8; ++i)
      mv += analogReadMilliVolts(PIN_BAT_ADC);
    mv /= 4;
    if (mv >= 3000 && mv <= 4350) {
      s["battery_mv"] = mv;
      s["battery_pct_estimate"] =
          constrain(map(mv, 3300, 4200, 0, 100), 0, 100);
    }
#endif
    s["waiting"] = waiting;
    s["last_result_ms"] = lastResultMs;
    s["uptime"] = millis();
    s["reset_reason"] = int(esp_reset_reason());
    s["psram"] = ESP.getPsramSize();
    s["heap"] = ESP.getFreeHeap();
#ifdef BUDDY_BENCH
    s["free8"] = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    s["largest8"] = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
#endif
    s["ip"] = stationAddress();
    s["live"] = connected;
    s["link"] = linkName(active);
    s["screen"] = int(page);
    s["menu_open"] = menuOpen;
#ifdef BUDDY_BENCH
    s["more"] = page == Inbox && nextOffset > reviewOffset;
    s["reviewed"] = page == Inbox && safe;
    s["offset"] = reviewOffset;
#endif
    s["trust_screen"] = int(trustPage);
    s["trusted"] = 0;
    for (int i = 0; i < trust::capacity; i++)
      if (trust::keyAt(i))
        s["trusted"] = s["trusted"].as<int>() + 1;
    s["width"] = layout.width();
    s["height"] = layout.height();
    String out;
    serializeJson(s, out);
    reply(link, out);
    return;
  }
#ifdef BUDDY_BENCH
  if (link == USB && d["cmd"] == "compare_code") {
    Serial.println(trustPage == Compare && d["code"] == trust::code()
                       ? "MATCH"
                       : "NO MATCH");
    return;
  }
  if (link == USB && d["cmd"] == "panel") {
    panelMatches = 0;
    checkPanel = true;
    draw();
    checkPanel = false;
    Serial.printf("LCD matches %d/300\n", panelMatches);
    return;
  }
  if (link == USB && d["cmd"] == "tap") {
    int16_t x = d["x"], y = d["y"];
    if (d["raw"] == true)
      layout.map(x, y);
    tap(x, y, d["ms"] | 100);
    draw();
    return;
  }
#ifdef BOARD_HAS_PSRAM
  if (link == USB && d["cmd"] == "frame") {
    // Freeze one frame and read its runs in numbered blocks. Continuous raw
    // RGB streams can overrun a slow USB host and tear across animations.
    static uint8_t *runs = (uint8_t *)ps_malloc(240 * 320 * 3);
    static unsigned length = 0;
    if (!runs)
      return;
    if (d["capture"] == true) {
      draw();
      const auto *pixels = (const uint16_t *)canvas.getPointer();
      length = 0;
      for (int i = 0; i < 240 * 320;) {
        int count = 1;
        while (count < 255 && i + count < 240 * 320 &&
               pixels[i] == pixels[i + count])
          count++;
        runs[length++] = count;
        runs[length++] = pixels[i] & 255;
        runs[length++] = pixels[i] >> 8;
        i += count;
      }
    }
    unsigned offset = d["offset"] | 0U;
    if (offset < length) {
      unsigned size = min(768U, length - offset);
      uint32_t checksum = 0;
      for (unsigned i = 0; i < size; i++)
        checksum = checksum * 31 + runs[offset + i];
      Serial.printf("FRAME %u %u %u %u\n", offset, length, size, checksum);
      Serial.write(runs + offset, size);
      Serial.println();
    }
    return;
  }
#endif
#endif
  if (d["ack"].is<const char *>()) {
    if (link != active || (!waiting && !uncertain) ||
        d["ack"] != pendingCommand || d["seq"] != actionSeq ||
        !d["ok"].is<bool>())
      return;
    lastResultMs = millis() - lastTap;
    waiting = false;
    uncertain = false;
    message(d["ok"] ? "Saved in ORC" : "Check ORC");
    return;
  }
}

// Compare only the item under review. A compact board can now reuse the
// snapshot document once a complete replacement has arrived in the other
// buffer.
static String reviewedItem(JsonObjectConst snapshot) {
  String value;
  if (page != Activity && page != Inbox && page != Confirm)
    return value;
  auto row = page == Activity ? snapshot["recent"][notice]
                              : snapshot["needs_you"][item];
  size_t length = measureJson(row);
  if (!value.reserve(length) || serializeJson(row, value) != length)
    return "";

  return value;
}

template <typename Input> static bool receiveMessage(Input line, Link link) {
  const auto depth = DeserializationOption::NestingLimit(8);
  StaticJsonDocument<64> filter, header;
  filter["v"] = true;
  // Inspect read-only input first. Zero-copy parsing changes its string bytes.
  if (deserializeJson(header, static_cast<const char *>(line),
                      DeserializationOption::Filter(filter), depth))
    return false;
  if (header["v"] != 1) {
    if (!deserializeJson(*incoming, line, depth))
      handleMessage(link);
    return false;
  }
  if (ota::active())
    return false;
  bool changed = !connected || active != link;
  bool wasAlert = connected && (*state)["mood"] == "attention";
  String oldValue = reviewedItem(state->as<JsonObjectConst>());
  // Fail closed if a complete but malformed snapshot replaces the old view.
  auto error = deserializeJson(*state, line, depth);
  auto d = state->as<JsonObjectConst>();
  if (error || d["v"] != 1 || !d["sessions"].is<JsonObjectConst>() ||
      !d["needs_you"].is<JsonArrayConst>() ||
      !d["recent"].is<JsonArrayConst>() || !d["mood"].is<const char *>() ||
      d.containsKey("cmd") || d.containsKey("ack")) {
    clearFeed();
    restartReview();
    down = false;
    return false;
  }
  bool alert = d["mood"] == "attention" && (changed || !wasAlert);
  if (page == Inbox || page == Confirm || page == Activity) {
    if (changed || oldValue.isEmpty() || oldValue != reviewedItem(d)) {
      page = Home;
      restartReview();
      down = false;
      message("Queue updated");
    }
  }
  for (auto &entry : submitted) {
    if (entry.isEmpty())
      continue;
    bool visible = false;
    for (auto r : tasks()) {
      if (r["id"] == entry) {
        visible = true;
        break;
      }
    }
    if (!visible)
      entry = "";
  }
  active = link;
  received = millis();
  connected = true;
  dirty = true;
  if (alert && sleeping)
    setSleeping(false);
  if (alert && !muted)
    sound::chime();
  reply(link, "{\"ack\":\"snapshot\",\"ok\":true}");
  return true;
}
void receiveLine(const String &line, Link link) {
  receiveMessage(line.c_str(), link);
}

bool receiveBufferedLine(char *line, Link link) {
  return receiveMessage(line, link);
}

void setup() {
  actionSeq = esp_random();
  Serial.setRxBufferSize(4096);
  Serial.setTxBufferSize(board::serialTxBytes);
  Serial.begin(115200);
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, LOW);
  lcd.init();
  displayPrefs.begin("buddy-display", false);
  int savedBrightness =
      displayPrefs.getUChar("brightness", board::defaultBrightness);
  if (savedBrightness >= 1 && savedBrightness <= 100)
    brightness = savedBrightness;
  inverted = displayPrefs.getBool("inverted", board::defaultInverted);
  lcd.invertDisplay(inverted);
  // On the classic ESP32 initialize the controller first, then allocate the
  // contiguous frame and both JSON pools before the smaller sprite.
#ifndef BOARD_HAS_PSRAM
  bool linksReady = beginLinks() && beginFrames();
#endif
  state = new DynamicJsonDocument(board::jsonCapacity);
  incoming = new DynamicJsonDocument(1024);
  bool displayReady =
      state->capacity() && incoming->capacity() && beginDisplay();
#ifdef BOARD_HAS_PSRAM
  bool linksReady = displayReady && beginLinks();
#endif
  if (!linksReady || !displayReady) {
    ota::confirmBoot(false);
    if (!board::concurrentRadios && !bluetoothActive() && networkSaved())
      switchRadio();
    lcd.fillScreen(TFT_BLACK);
    lcd.drawString("Insufficient memory", 15, 120, 2);
    digitalWrite(TFT_BL, HIGH);
    while (true) {
      Serial.println("Insufficient memory");
      delay(3000);
    }
  }
  hasTouch = touch::begin();
  if (sound::begin())
    sound::setVolume(displayPrefs.getUChar("volume", 50));
  draw();
  ledcSetup(0, 5000, 8);
  ledcAttachPin(TFT_BL, 0);
  backlight();
  ota::confirmBoot(hasTouch && sound::ready);
  Serial.println("ORC Buddy ready");
}
void loop() {
  bool updating = ota::active();
  pollLinks();
  ota::poll();
  if (updating != ota::active()) {
    down = false;
    dirty = true;
  }
  uint32_t now = millis();
  if (trustPage == Pair && trust::code().length())
    trustScreen(Compare);
  if ((trustPage == Pair || trustPage == Compare) && !pairingOpen()) {
    trustScreen(Closed);
    message("Pairing ended");
  }
  if ((trustPage == List || trustPage == Forget) && now - trustSince > 90000)
    trustScreen(Closed);
  if (connected && now - received > 30000) {
    connected = false;
    page = Home;
    state->clear();
    dirty = true;
  }
  if (waiting && (now - lastTap > 30000 || !connected)) {
    waiting = false;
    uncertain = true;
    message("Verify in ORC");
  }
  int16_t x, y;
  if (hasTouch && touch::read(x, y)) {
    layout.map(x, y);
    if (!down) {
      down = true;
      pressed = now;
      startX = x;
      startY = y;
    }
    if (abs(x - startX) > 14 || abs(y - startY) > 14)
      startY = -100;
  } else if (down) {
    down = false;
    if (sleeping)
      setSleeping(false);
    else if (startY >= 0 && now - pressed >= 25)
      tap(startX, startY, now - pressed);
  }
  if (!sleeping &&
      (dirty ||
       now - drawn >= (page == Home || down || toast.length() ? 75 : 1000)))
    draw();
  delay(5);
}
