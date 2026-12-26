#include "appearance.h"
#include "board.h"
#include "idle.h"
#include "link.h"
#include "ota.h"
#include "recent.h"
#include "release.h"
#include "settings.h"
#include "sound.h"
#include "touch.h"
#include "trust.h"
#include <Arduino.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <TFT_eSPI.h>
#include <esp_ota_ops.h>
#ifdef BUDDY_DEEP_SLEEP
#include <driver/gpio.h>
#include <esp_sleep.h>
#endif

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
#ifdef BOARD_HAS_PSRAM
DynamicJsonDocument *staging;
#endif
int displayedComputer = -1;
Link active = USB;
enum Screen {
  Home,
  Inbox,
  Activity,
  Confirm,
  Sessions,
  Providers,
  SessionDetail
};
Screen page = Home;
bool menuOpen = false, choosingTheme = false;
using appearance::Theme;
Theme themeChoice = Theme::Follow, currentTheme = Theme::Charcoal;
Theme workspaceTheme = Theme::Charcoal;
appearance::Palette ui;
int brightness = board::defaultBrightness;
bool sleeping = false, saver = false;
#ifdef BUDDY_ES8311
micWake::Level micLevel = micWake::Level::Off;
#endif
IdlePolicy idle;
uint32_t lastInteraction = 0;
int quotaIndex = 0, sessionIndex = 0, providerStart = 0;
String savedQuota, selectedSession;
int recentPage = 0;
bool inverted = board::defaultInverted;
enum TrustPage { Closed, List, Pair, Compare, Forget, Manage, Connection };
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

using MenuButton = appearance::Rect;

SettingsLayout settingsLayout() {
#ifdef BUDDY_ES8311
  return ::settingsLayout(layout.wide, sound::ready);
#else
  return ::settingsLayout(layout.wide, false);
#endif
}
// Map the same roles to CYD palette indices or direct Freenove RGB565 values.
// TFT_eSPI allocates its 4-bit color map with the sprite. Recolor it in place.
void applyTheme(Theme theme) {
  currentTheme = theme;
  ui = appearance::palette(theme);
  if (board::colorDepth == 4) {
    uint8_t index = 0;
    for (auto slot :
         {&ui.bg, &ui.panel, &ui.dim, &ui.foreground, &ui.success, &ui.progress,
          &ui.warning, &ui.error, &ui.onAccent, &ui.divider, &ui.codex,
          &ui.claude, &ui.alibaba, &ui.prompt}) {
      canvas.setPaletteColor(index, *slot);
      *slot = index++;
    }
  }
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
  applyTheme(appearance::resolve(themeChoice, nullptr));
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
void text(String s, int x, int y, uint16_t color = ui.foreground, int font = 2,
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
void button(String label, int x, int y, int w, uint16_t color = ui.panel) {
  box(x, y, w, 41, color);
  canvas.setFreeFont(&FreeSansBold9pt7b);
  text(label, x + w / 2, y + 20,
       color == ui.panel ? ui.foreground : ui.onAccent,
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
bool wrap(String s, int y, int lines, uint16_t color = ui.foreground,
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
// TFT_eSPI anti-aliasing mixes RGB values, which are invalid palette indices.
void stroke(int x, int y, int endX, int endY, int width, uint16_t color) {
  if (board::colorDepth != 4) {
    canvas.drawWideLine(x, y, endX, endY, width, color);
    return;
  }
  // Offset across the line's minor axis so rotating edges never disappear.
  const bool steep = abs(endY - y) > abs(endX - x);
  for (int i = -width / 2; i < (width + 1) / 2; ++i) {
    const int dx = steep ? i : 0, dy = steep ? 0 : i;
    canvas.drawLine(x + dx, y + dy, endX + dx, endY + dy, color);
  }
}
void mark(int x, int y, int radius, float angle, uint16_t color) {
  int px[4], py[4];
  for (int i = 0; i < 4; ++i) {
    float a = angle + i * PI / 2;
    px[i] = x + roundf(radius * cosf(a));
    py[i] = y + roundf(radius * sinf(a));
  }
  const int width = max(2, (radius * 44 + 140) / 280);
  for (int i = 0; i < 4; ++i) {
    stroke(px[i], py[i], px[(i + 1) % 4], py[(i + 1) % 4], width, color);
    if (board::colorDepth == 4)
      canvas.fillCircle(px[i], py[i], width / 2, color);
  }
  for (int i = 0; i < 4; ++i) {
    px[i] = x + (px[i] - x) * 118 / 280;
    py[i] = y + (py[i] - y) * 118 / 280;
  }
  canvas.fillTriangle(px[0], py[0], px[1], py[1], px[2], py[2], color);
  canvas.fillTriangle(px[2], py[2], px[3], py[3], px[0], py[0], color);
}
void screensaver() {
  const int cx = layout.half(), cy = layout.height() / 2;
  const float angle = (frameTime % 18000U) * (2.f * PI / 18000.f);
  mark(cx, cy, 46, angle, ui.foreground);
  const char *hint = "Tap to wake";
#ifdef BUDDY_ES8311
  if (sound::ready && micLevel != micWake::Level::Off)
    hint = "Tap or clap to wake";
#endif
  text(hint, cx, layout.height() - 30, ui.dim);
}
JsonArray sessionsList() { return (*state)["activity"].as<JsonArray>(); }
JsonArray quotas() { return (*state)["limits"].as<JsonArray>(); }
String resetIn(uint32_t reset) {
  const uint32_t now = (*state)["t"] | 0U;
  if (!reset || reset <= now)
    return "Usage";
  uint32_t mins = (reset - now + 59) / 60;
  if (mins >= 1440)
    return "Resets in " + String(mins / 1440) + "d " + String(mins / 60 % 24) +
           "h";
  if (mins >= 60)
    return "Resets in " + String(mins / 60) + "h " + String(mins % 60) + "m";
  return "Resets in " + String(mins) + "m";
}
int summaryTop() { return layout.wide ? 125 : 179; }
String quotaKey(int i) {
  auto q = quotas()[i];
  return String(q["provider"] | "") + "|" + String(q["window"] | "");
}
String quotaName(int i) {
  auto q = quotas()[i];
  String name = q["provider"] | "Plan";
  if (name.length())
    name.setCharAt(0, toupper((unsigned char)name[0]));
  String period = q["window"] | "";
  period.replace(" window", "");
  return period.length() ? name + "  " + period : name;
}
String quotaStatus(int i) {
  auto q = quotas()[i];
  if (q["used"].is<int>())
    return String(q["used"].as<int>()) + "%";
  return q["status"] == "signed_out" ? "Signed out" : "No data";
}
String providerBrand(int index) {
  auto q = quotas()[index];
  String brand = q["brand"] | (q["provider"] | "");
  brand.toLowerCase();
  if (brand == "claude code")
    return "claude";
  return brand;
}

// Provider marks use the panel as their background. Classic CYD sprites
// have a fixed palette and cannot blend arbitrary RGB565 values.
void providerMark(int index, int x, int y) {
  const String brand = providerBrand(index);
  if (brand == "codex") {
    // Codex app cloud and terminal prompt.
    const uint16_t cloud = ui.codex;
    for (int i = 0; i < 6; ++i) {
      float angle = (i * 60 - 100) * PI / 180;
      int cx = x + roundf(5 * cosf(angle)), cy = y + roundf(5 * sinf(angle));
      if (board::colorDepth == 4)
        canvas.fillCircle(cx, cy, 7, cloud);
      else
        canvas.fillSmoothCircle(cx, cy, 7, cloud);
    }
    uint16_t prompt = ui.prompt;
    stroke(x - 5, y - 4, x - 3, y, 2, prompt);
    stroke(x - 3, y, x - 5, y + 4, 2, prompt);
    box(x, y + 2, 7, 2, prompt, 1);
  } else if (brand == "claude") {
    const uint16_t orange = ui.claude;
    for (int i = 0; i < 12; ++i) {
      float a = (i * 30 + 5) * PI / 180;
      int r = i % 3 == 0 ? 10 : 12;
      stroke(x, y, x + roundf(r * cosf(a)), y + roundf(r * sinf(a)), 2, orange);
    }
  } else if (brand == "alibaba") {
    const uint16_t orange = ui.alibaba;
    box(x - 12, y - 8, 25, 17, orange, 4);
    box(x - 9, y - 5, 19, 11, ui.panel, 2);
    canvas.fillRect(x - 4, y - 8, 9, 17, ui.panel);
    canvas.fillRect(x - 3, y - 1, 7, 3, orange);
  } else {
    text(brand.length() ? brand.substring(0, 1) : "?", x, y, ui.dim, bodyFont);
  }
}

void providerList() {
  const int count = quotas().size(), w = layout.width(), nav = layout.nav(),
            step = layout.wide ? 49 : 63;
  if (providerStart >= count)
    providerStart = 0;
  text("Select usage", layout.half(), 19, ui.foreground, bodyFont);
  for (int row = 0; row < 3 && providerStart + row < count; row++) {
    int i = providerStart + row, y = 38 + row * step;
    box(10, y, w - 20, step - 5, ui.panel, 9);
    if (i == quotaIndex)
      box(10, y + 6, 4, step - 17, ui.progress, 2);
    String status = quotaStatus(i);
    int cy = y + (step - 5) / 2;
    if (quotas()[i]["used"].is<int>()) {
      cy -= 5;
      const int track = w - 44;
      int filled =
          track * constrain(quotas()[i]["used"].as<int>(), 0, 100) / 100;
      box(22, cy + 15, track, 4, ui.divider, 2);
      if (filled)
        box(22, cy + 15, filled, 4, ui.progress, min(2, filled / 2));
    }
    providerMark(i, 32, cy);
    const int room = w - 76 - textWidth(status, 2);
    const String name = quotaName(i);
    const int font = textWidth(name, bodyFont) <= room ? bodyFont : 2;
    text(fit(name, room, font), 51, cy, ui.foreground, font, ML_DATUM);
    text(status, w - 20, cy,
         quotas()[i]["used"].is<int>() ? ui.foreground : ui.dim, 2, MR_DATUM);
  }
  button("Back", 10, nav, layout.half() - 13);
  if (count > 3)
    button("More  >", layout.half() + 3, nav, layout.half() - 13);
}
String tokenText(JsonVariantConst tokens) {
  if (!tokens.is<uint64_t>())
    return "";
  uint64_t value = tokens.as<uint64_t>();
  if (value >= 1000000000ULL)
    return String(value / 1000000000.0, 1) + "B";
  return compact(long(value));
}

uint16_t stateColor(const String &status) {
  if (status == "Waiting")
    return ui.warning;
  if (status == "Working")
    return ui.success;
  if (status == "Error")
    return ui.error;
  return ui.dim;
}

String agentLabel(JsonObjectConst row) {
  String agent = row["agent"] | "Agent";
  if (agent.length())
    agent.setCharAt(0, toupper((unsigned char)agent[0]));
  return agent;
}

String ageLabel(uint32_t at) {
  if (!at)
    return "";
  uint32_t now = ((*state)["t"] | 0U) + (millis() - received) / 1000;
  const uint32_t elapsed = now > at ? now - at : 0;
  if (elapsed < 60)
    return "now";
  if (elapsed < 3600)
    return String(elapsed / 60) + "m";
  if (elapsed < 86400)
    return String(elapsed / 3600) + "h";
  return String(elapsed / 86400) + "d";
}

String sessionAge(JsonObjectConst row) { return ageLabel(row["at"] | 0U); }

void focusRow(int top) {
  const int w = layout.width(), y = top + 13;
  auto rows = sessionsList();
  if (!rows.size()) {
    text("No recent sessions", layout.half(), (top + layout.nav()) / 2 - 4,
         ui.dim, bodyFont);
    return;
  }
  auto row = rows[0];
  String status = row["state"] | "Idle";
  int working = (*state)["sessions"]["working"] | 0;
  int waitingCount = (*state)["sessions"]["waiting"] | 0;
  const bool multiple = working + waitingCount > 1;
  const bool quiet = !working && !waitingCount;
  const uint16_t color = stateColor(status);
  canvas.fillCircle(19, y, 4, color);
  String heading, right;
  if (multiple) {
    String attention =
        String(waitingCount) + (waitingCount == 1 ? " needs you" : " need you");
    heading = working ? String(working) + " Working" : attention;
    right = working && waitingCount ? attention : agentLabel(row);
  } else if (quiet) {
    heading = status == "Error" ? "Error" : "Last activity";
    right = sessionAge(row);
    if (right.length() && right != "now")
      right += " ago";
  } else {
    heading = status + "  " + agentLabel(row);
    right = tokenText(row["tokens"]);
    if (right.length() && layout.wide)
      right += " tokens";
  }
  text(fit(heading, w - 56 - textWidth(right, 2)), 30, y,
       multiple && working ? ui.success : color, 2, ML_DATUM);
  text(right, w - 16, y, multiple && waitingCount ? ui.warning : ui.foreground,
       2, MR_DATUM);
  String name = row["name"] | "Session";
  if (quiet || (multiple && working && waitingCount))
    name = agentLabel(row) + " / " + name;
  const int available = w - 48;
  int font = textWidth(name, bodyFont) <= available ? bodyFont : 2;
  if (!layout.wide && textWidth(name, font) > available) {
    wrap(name, y + 24, 2);
    text("Sessions  >", w - 16, y + 63, ui.progress, 2, MR_DATUM);
  } else {
    text(fit(name, available, font), 16, y + 25, ui.foreground, font, ML_DATUM);
    text(">", w - 16, y + 25, ui.progress, 2, MR_DATUM);
  }
}

void home() {
  int w = layout.width(), half = layout.half(), nav = layout.nav(),
      bottom = summaryTop();
  if (!connected) {
    mark(layout.wide ? 81 : half, layout.wide ? 106 : 118, 38, 0,
         ui.foreground);
    int x = layout.wide ? 246 : half, y = layout.wide ? 90 : 215;
    text("Waiting for", x, y - 11, ui.dim);
    text("ORC bridge", x, y + 12, ui.foreground, bodyFont);
    String ip = stationAddress();
    text(ip.length() ? ip : "USB  /  BLE  /  Wi-Fi", half, nav + 20, ui.dim);
    return;
  }
  const int top = 37;
  const int by = layout.wide ? 82 : 97;
  box(10, top, w - 20, bottom - top - 4, ui.panel, 12);
  int count = quotas().size();
  if (quotaIndex >= count)
    quotaIndex = 0;
  if (count) {
    auto q = quotas()[quotaIndex];
    providerMark(quotaIndex, 32, top + 20);
    int percent = constrain(q["used"].as<int>(), 0, 100);
    String name = quotaName(quotaIndex);
    uint16_t accent = percent >= 95   ? ui.error
                      : percent >= 80 ? ui.warning
                                      : ui.progress;
    int room = q["used"].is<int>() ? w - 130 : w - 72;
    int font = textWidth(name, bodyFont) <= room ? bodyFont : 2;
    text(fit(name, room, font), 51, top + 20, ui.foreground, font, ML_DATUM);
    if (q["used"].is<int>()) {
      text(String(percent) + "%", w - 21, top + 20, accent, 4, MR_DATUM);
      const int track = w - 44;
      box(22, by, track, 10, ui.divider, 5);
      int filled = track * percent / 100;
      if (filled)
        box(22, by, filled, 10, accent, min(5, filled / 2));
      String daily = tokenText((*state)["tokens_today"]);
      const bool showDaily = percent == 0 && daily.length();
      text(showDaily && layout.wide ? daily + " tokens today"
                                    : resetIn(q["reset"] | 0U),
           22, by + 23, ui.dim, 2, ML_DATUM);
      if (!layout.wide)
        text(showDaily ? daily + " tokens today"
                       : String(100 - percent) + "% remaining",
             half, by + 56, ui.dim);
    } else {
      text(quotaStatus(quotaIndex), 22, by + 8, ui.dim, bodyFont, ML_DATUM);
    }
    if (count > 1)
      text("Plans  >", w - 22, by + 23, ui.progress, 2, MR_DATUM);
    else if (q["used"].is<int>())
      text("used", w - 22, by + 23, ui.dim, 2, MR_DATUM);
  } else {
    mark(32, top + 20, 12, 0, ui.foreground);
    String daily = tokenText((*state)["tokens_today"]);
    if (daily.length()) {
      text("Tokens today", 52, top + 20, ui.foreground, bodyFont, ML_DATUM);
      text(daily, half, (top + bottom) / 2 + 13, ui.foreground, 4);
    } else {
      text("Usage", 52, top + 20, ui.foreground, bodyFont, ML_DATUM);
      text("No account data", half, (top + bottom) / 2 + 12, ui.dim);
    }
  }
  focusRow(bottom);
  const int split = w * 44 / 100;
  button("Requests " + compact(tasks().size()), 10, nav, split - 13,
         tasks().size() ? ui.warning : ui.panel);
  String countText = compact((*state)["unread"] | 0);
  String label = "Notifications " + countText;
  if (textWidth(label, 2) > w - split - 21)
    label = "Alerts " + countText;
  button(label, split + 3, nav, w - split - 13,
         (*state)["unread"].as<int>() ? ui.progress : ui.panel);
}
void recentSessions() {
  RecentLayout list{layout.wide};
  const int count = sessionsList().size(), w = layout.width(),
            nav = layout.nav();
  const int pages = list.pages(count);
  recentPage = min(recentPage, pages - 1);
  text("Sessions   " + String(recentPage + 1) + " / " + String(pages),
       layout.half(), layout.wide ? 17 : 46, ui.foreground);
  if (!count)
    text("No recent sessions", layout.half(), nav / 2, ui.dim, bodyFont);
  for (int i = 0; i < list.perPage; ++i) {
    int index = recentPage * list.perPage + i;
    if (index >= count)
      break;
    auto row = sessionsList()[index];
    int top = list.top() + i * list.step(), cy = top + (list.step() - 2) / 2;
    String status = row["state"] | "Idle";
    uint16_t color = stateColor(status);
    String tail = status == "Idle"      ? sessionAge(row)
                  : status == "Working" ? String("Live")
                  : status == "Waiting" ? String("Wait")
                                        : status;
    box(10, top, w - 20, list.step() - 2, ui.panel, 7);
    canvas.fillCircle(20, cy, 4, color);
    const int start = layout.wide ? 98 : 84;
    text(fit(agentLabel(row), start - 34), 30, cy, color, 2, ML_DATUM);
    int room = w - 27 - start - textWidth(tail, 2);
    String name = row["name"] | "Session";
    int font = textWidth(name, bodyFont) <= room ? bodyFont : 2;
    text(fit(name, room, font), start, cy, ui.foreground, font, ML_DATUM);
    text(tail, w - 17, cy, color, 2, MR_DATUM);
  }
  button("Home", 10, nav, layout.prevX() - 16);
  if (recentPage > 0)
    button("Prev", layout.prevX(), nav, layout.nextX() - layout.prevX() - 6);
  if (recentPage + 1 < pages)
    button("Next", layout.nextX(), nav, w - layout.nextX() - 10);
}

int sessionRequest() {
  const char *id = sessionsList()[sessionIndex]["request"] | "";
  if (*id)
    for (int i = 0; i < int(tasks().size()); ++i)
      if (tasks()[i]["id"] == id)
        return i;
  return -1;
}

CacheWindow rowWindow(JsonObjectConst row) {
  uint32_t now = (*state)["t"] | 0U;
  if (now)
    now += (millis() - received) / 1000;
  return cacheWindow(now, row["cold_after"] | 0U);
}

String cacheHeading(JsonObjectConst row) {
  if (!row["cached"].is<uint64_t>())
    return "Cached";
  int pct =
      cachePercent(row["cached"].as<uint64_t>(), row["tokens"].as<uint64_t>());
  return pct < 0 ? String("Cached") : "Cached " + String(pct) + "%";
}

const char *cacheHint(JsonObjectConst row) {
  return cacheEvent(rowWindow(row), row["last_hit"].is<bool>(),
                    row["last_hit"] | false);
}

String cacheAge(JsonObjectConst row) {
  if (rowWindow(row) != CacheWindow::Unknown || !row["last_hit"].is<bool>())
    return "";
  String age = ageLabel(row["cache_at"] | 0U);
  if (!age.length())
    return "Last req.";
  return age == "now" ? "Just now" : age + " ago";
}

void sessionDetails() {
  const int w = layout.width(), nav = layout.nav(), half = layout.half();
  const int top = layout.wide ? 37 : 62;
  auto row = sessionsList()[sessionIndex];
  String hint = cacheHint(row);
  String eventAge = cacheAge(row);
  const bool hasRequest = sessionRequest() >= 0;
  // A request uses the footer. Keep the latest observation visible above it.
  String heading = "Session details";
  if (hasRequest && hint.length())
    heading = hint + (eventAge.length() ? "  " + eventAge : String(""));
  text(heading, half, layout.wide ? 17 : 46, ui.foreground);
  String status = row["state"] | "Idle";
  box(10, top, w - 20, nav - top - 9, ui.panel);
  text(fit(agentLabel(row), w - 145, bodyFont), 21, top + 17, ui.progress,
       bodyFont, ML_DATUM);
  text(status, w - 22, top + 17, stateColor(status), bodyFont, MR_DATUM);
  wrap(row["name"] | "Session", top + 40, layout.wide ? 2 : 4);
  String age = sessionAge(row);
  if (age.length() && age != "now")
    age += " ago";
  text(fit(row["model"] | "", w - 54 - textWidth(age, 2)), 21, nav - 70, ui.dim,
       2, ML_DATUM);
  text(age, w - 21, nav - 70, ui.dim, 2, MR_DATUM);
  String session = tokenText(row["tokens"]);
  String cached = tokenText(row["cached"]);
  CacheWindow window = rowWindow(row);
  uint16_t color = window == CacheWindow::Open        ? ui.success
                   : window == CacheWindow::MayBeCold ? ui.warning
                                                      : ui.dim;
  const int left = (half + 12) / 2;
  text("Session tokens", left, nav - 46, ui.dim);
  text(session.length() ? session : String("No data"), left, nav - 25,
       ui.foreground, bodyFont);
  canvas.drawFastVLine(half, nav - 51, 33, ui.divider);
  text(cacheHeading(row), w - left, nav - 46, color);
  text(cached.length() ? cached : String("No data"), w - left, nav - 25, color,
       bodyFont);
  button("Sessions", 10, nav, layout.prevX() - 16);
  if (hasRequest) {
    button("View request", layout.prevX(), nav, w - layout.prevX() - 10,
           ui.warning);
  } else {
    if (cached.length() && hint.length()) {
      const int space = layout.nextX() - layout.prevX();
      const int cx = layout.prevX() + space / 2 - 3;
      const uint16_t eventColor = window != CacheWindow::Unknown ? color
                                  : row["last_hit"].as<bool>()   ? ui.success
                                                                 : ui.warning;
      if (window == CacheWindow::MayBeCold && textWidth(hint, 2) > space) {
        hint = "May be";
        eventAge = "cold";
      }
      text(fit(hint, space), cx, nav + (eventAge.length() ? 11 : 20),
           eventColor);
      if (eventAge.length())
        text(fit(eventAge, space), cx, nav + 29, ui.dim);
    }
    button("Home", layout.nextX(), nav, w - layout.nextX() - 10);
  }
}
int linkedRequest() {
  const char *id = news()[notice]["request"] | "";
  if (!*id)
    return -1;
  for (int i = 0; i < int(tasks().size()); ++i)
    if (tasks()[i]["id"] == id)
      return i;
  return -1;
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
    text((feed ? String("Notifications  ") : String("Requests  ")) + position,
         155, 17, ui.foreground);
  } else {
    text(feed ? "Notifications" : "Requests", 12, 52, ui.foreground, 4,
         ML_DATUM);
    text(position, 224, 52, ui.dim, 2, MR_DATUM);
  }
  box(10, top, layout.width() - 20, action - top - 8, ui.panel);
  safe = false;
  nextOffset = 0;
  if (!total)
    text(feed ? "No recent updates" : "You're caught up", half,
         (top + action) / 2, ui.foreground);
  else if (feed) {
    auto n = news()[notice];
    text(n["unread"].as<bool>() ? "UNREAD" : "READ", 20, titleY, ui.progress,
         bodyFont, ML_DATUM);
    wrap(n["line"].as<String>(), promptY, layout.wide ? 3 : 4);
    if (linkedRequest() >= 0)
      button("Review request  >", 10, action, layout.width() - 20, ui.warning);
    else if (n["unread"])
      button("Mark read", 10, action, layout.width() - 20, ui.progress);
  } else {
    auto r = tasks()[item];
    String project = r["project"] | "ORC";
    String title = r["title"] | "";
    String prompt = r["hint"] | "";
    String header = project + " / " + title;
    bool eligible = r["actionable"].as<bool>() && printable(header) &&
                    printable(prompt) && !prompt.isEmpty() &&
                    !submittedAlready(r["id"].as<String>());
    // A long title must be reviewed in full, just like a long command.
    if (eligible && textWidth(header, bodyFont) > layout.content()) {
      String full;
      if (full.reserve(header.length() + prompt.length() + 3) &&
          full.concat(header) && full.concat(" | ") && full.concat(prompt)) {
        prompt = std::move(full);
        header = r["kind"] == "approval" ? "Approval request" : "Question";
      } else
        eligible = false;
    }
    text(fit(header, layout.content(), bodyFont), 20, titleY, ui.warning,
         bodyFont, ML_DATUM);
    int remaining = 0;
    safe = wrap(prompt.substring(reviewOffset), promptY, layout.wide ? 3 : 5,
                ui.foreground, eligible ? &remaining : nullptr) &&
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
             decision == "deny" ? ui.error : ui.success);
      text(fit(approval ? "Check the request above" : option,
               layout.width() - 26),
           half, nav + 20, ui.foreground);
      if (down && startX >= layout.confirmX() && startY >= action &&
          startY < action + 41)
        box(layout.confirmX(), action + 43,
            int(min(850U, frameTime - pressed) *
                (layout.width() - layout.confirmX() - 10) / 850),
            3, ui.foreground, 1);
      return;
    }
    if (nextOffset > reviewOffset)
      button("Read more  >", 10, action, layout.width() - 20, ui.progress);
    else if (!safe)
      text("Review in ORC", half, action + 20, ui.warning, bodyFont);
    else if (approval) {
      button("Deny", 10, action, half - 13, ui.error);
      button("Allow", half + 3, action, half - 13, ui.success);
    } else {
      button(option, 10, action, layout.optionX() - 16, ui.progress);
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
  idle.observe(millis(), false, 0, 0);
  saver = false;
  state->clear();
  page = Home;
  dirty = true;
}
void drawTrust() {
  int half = layout.half(), w = layout.width(), y = layout.nav();
  if (trustPage == Connection) {
    const ConnectionLayout m(layout.wide);
    const char *labels[] = {"Auto",  "USB",        "Bluetooth",
                            "Wi-Fi", "Disconnect", "Back"};
    text("Connection", half, 21, ui.foreground, bodyFont);
    for (int i = 0; i < 6; i++)
      button(labels[i], m.x(i), m.y(i), m.width(),
             i == int(connectionMode()) ? ui.progress : ui.panel);
    return;
  }
  text(trustPage == List ? "ORC  /  PAIRING" : "ORC", 12, 17, ui.foreground, 2,
       ML_DATUM);
  if (trustPage == List && !board::automaticLinks && bluetoothActive() &&
      networkSaved()) {
    box(w - 104, 2, 94, 29, ui.progress, 6);
    text("Use Wi-Fi", w - 57, 17, ui.onAccent);
  }
  if (trustPage == List) {
    if (board::automaticLinks) {
      box(w - 108, 2, 98, 30, ui.progress, 6);
      text("Connection", w - 59, 17, ui.onAccent, 2);
    }
    if (pendingComputer() >= 0)
      text(
          fit("Waiting: " + trust::nameAt(pendingComputer()), w - 20, bodyFont),
          half, 46, ui.warning, bodyFont);
    else
      text("Trusted computers", half, 46, ui.foreground, 4);
    int step = layout.wide ? 30 : 44;
    for (int i = 0; i < trust::capacity; i++) {
      String label = trust::nameAt(i);
      int top = 65 + i * step;
      box(10, top, w - 20, step - 4, ui.panel);
      if (label.length()) {
        const int cy = top + step / 2 - 2;
        const bool current = connectedComputer() == i,
                   pending = pendingComputer() == i;
        String info = pending ? "Cancel" : computerTransport(i);
        uint16_t accent = current ? ui.success : pending ? ui.warning : ui.dim;
        if (current || pending)
          canvas.fillCircle(20, cy, 4, accent);
        int more = w - 51;
        text(fit(label, more - 35 - textWidth(info, 2), bodyFont), 30, cy,
             current ? ui.success : ui.foreground, bodyFont, ML_DATUM);
        text(info, more - 5, cy, accent, 2, MR_DATUM);
        canvas.drawFastVLine(more, cy - 8, 16, ui.divider);
        for (int j = -1; j <= 1; ++j)
          canvas.fillCircle(more + 20 + j * 6, cy, 2, ui.dim);
      } else
        text("Available", 20, top + step / 2 - 2, ui.dim, bodyFont, ML_DATUM);
    }
    button("Back", 10, y, half - 13);
    button(!bluetoothActive() && !board::automaticLinks ? "Use BLE"
           : trust::freeSlot() < 0                      ? "Full"
                                                        : "Add PC",
           half + 3, y, half - 13,
           bluetoothActive() && trust::freeSlot() < 0 ? ui.panel : ui.progress);
    return;
  }
  int mid = y / 2 + 8;
  if (trustPage == Manage) {
    bool enabled = trust::autoUpdates(selectedPC);
    text(fit(trust::nameAt(selectedPC), w - 20, bodyFont), half, 44,
         ui.foreground, bodyFont);
    text(enabled ? "Auto updates: On" : "Auto updates: Off", half, 76,
         enabled ? ui.success : ui.foreground, 4);
    text(enabled ? "Signed releases while idle" : "Enable for this PC only",
         half, 105, ui.dim);
    button("Forget computer", 10, y - 54, w - 20);
    button("Back", 10, y, half - 13);
    button(enabled ? "Off  1s" : "On  1s", half + 3, y, half - 13, ui.progress);
    if (down && startX >= half + 3 && startY >= y)
      box(half + 3, y + 43,
          int(min(1000U, frameTime - pressed) * (half - 13) / 1000), 3,
          ui.foreground, 1);
    return;
  }
  if (trustPage == Pair) {
    text("Ready to pair", half, mid - 48, ui.foreground, 4);
    text("On your computer, run", half, mid - 12, ui.dim);
    box(10, mid + 6, w - 20, 36, ui.panel);
    text("radio.py --pair-ble", half, mid + 24, ui.foreground);
    text("Keep Buddy nearby", half, mid + 59, ui.dim);
    button("Cancel", 10, y, w - 20);
    return;
  }
  bool compare = trustPage == Compare;
  text(compare ? "Match the code" : "Forget computer?", half, mid - 49,
       ui.foreground, 4);
  String label = compare ? trust::name() : trust::nameAt(selectedPC);
  text(fit(label, w - 18), half, mid - 18, ui.foreground);
  box(10, mid + 1, w - 20, 43, ui.panel);
  if (compare) {
    String code = trust::code();
    text(code.substring(0, 3) + "  " + code.substring(3), half, mid + 22,
         ui.foreground, 4);
  } else
    text("Access will be revoked", half, mid + 22, ui.error);
  text(compare ? "Only allow a matching code" : "Pair again to reconnect", half,
       mid + 62, ui.dim);
  button(compare ? "Deny" : "Cancel", 10, y, half - 13);
  button(compare ? "Hold: allow" : "Hold: forget", half + 3, y, half - 13,
         compare ? ui.success : ui.error);
  if (down && startX >= half + 3 && startY >= y)
    box(half + 3, y + 43,
        int(min(900U, frameTime - pressed) * (half - 13) / 900), 3,
        ui.foreground, 1);
}
void trustTap(int x, int y, uint32_t duration) {
  int half = layout.half(), nav = layout.nav();
  if (trustPage == Connection) {
    int i = ConnectionLayout(layout.wide).hit(x, y);
    if (i < 0)
      return;
    if (i != 5 && (waiting || !chooseConnection(LinkMode(i)))) {
      message(i == 3 && !networkSaved() ? "Set up Wi-Fi first" : "Link busy");
      return;
    }
    trustScreen(List);
    return;
  }
  if (trustPage == List && board::automaticLinks && x >= layout.width() - 108 &&
      x < layout.width() - 10 && y >= 2 && y < 32) {
    trustScreen(Connection);
    return;
  }
  if (trustPage == List && !board::automaticLinks && bluetoothActive() &&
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
      if (board::automaticLinks && x < layout.width() - 51) {
        if (!waiting)
          selectComputer(i);
        trustSince = millis();
        dirty = true;
      } else {
        selectedPC = i;
        trustScreen(firmware::configured ? Manage : Forget);
      }
    }
    return;
  }
  if (trustPage == Manage && y >= nav - 54 && y < nav - 13 && x >= 10 &&
      x < layout.width() - 10) {
    trustScreen(Forget);
    return;
  }
  if (y < nav || y >= nav + 41 || x < 10 || x >= layout.width() - 10)
    return;
  if (trustPage == Manage) {
    if (x < half - 3)
      trustScreen(List);
    else if (x >= half + 3 && duration >= 1000 &&
             millis() - trustSince >= 1200) {
      if (!trust::setAutoUpdates(selectedPC, !trust::autoUpdates(selectedPC))) {
        trustScreen(Closed);
        message("Could not save");
      }
      trustSince = millis();
    }
    return;
  }
  if (trustPage == List) {
    if (x < half - 3) {
      trustScreen(Closed);
      choosingTheme = false;
      menuOpen = true;
    } else if (x >= half + 3 && !bluetoothActive() && !board::automaticLinks) {
      switchRadio();
    } else if (x >= half + 3 && trust::freeSlot() >= 0) {
      if (board::automaticLinks && !chooseConnection(LinkMode::Bluetooth)) {
        message("Bluetooth unavailable");
        return;
      }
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
    bool current = selectedPC == displayedComputer;
    bool ok = revokeComputer(selectedPC);
    if (current && ok)
      clearFeed();
    trustScreen(Closed);
    message(ok ? "Access revoked" : "Could not revoke");
  }
}
void drawAppearance() {
  const auto back = settingsLayout().back;
  button("Back", back.x, back.y, back.width);
  text("Appearance", layout.width() - 12, 26, ui.foreground, bodyFont,
       MR_DATUM);
  const char *labels[] = {"Follow ORC", "Charcoal", "Black", "Light"};
  for (int i = 0; i < appearance::count; ++i) {
    const auto row = appearance::option(layout.wide, i);
    const bool chosen = themeChoice == Theme(i);
    const int y = row.y + 20;
    box(row.x, row.y, row.width, 41, ui.panel);
    canvas.drawCircle(30, y, 7, chosen ? ui.progress : ui.dim);
    if (chosen)
      canvas.fillCircle(30, y, 4, ui.progress);
    text(labels[i], 49, y, ui.foreground, bodyFont, ML_DATUM);
    if (i == 0)
      text(workspaceTheme == Theme::Light ? "Light" : "Dark",
           layout.width() - 22, y, ui.dim, 2, MR_DATUM);
  }
}

void drawSettings() {
  if (choosingTheme) {
    drawAppearance();
    return;
  }
  const auto m = settingsLayout();
  const int mid = layout.half();
  auto action = [](const MenuButton &b, const char *label) {
    button(label, b.x, b.y, b.width);
  };
  auto setting = [](const MenuButton &b, const char *label, const char *value) {
    box(b.x, b.y, b.width, 41, ui.panel);
    text(label, b.x + 12, b.y + 20, ui.foreground, bodyFont, ML_DATUM);
    text(value, b.x + b.width - 12, b.y + 20, ui.foreground, bodyFont,
         MR_DATUM);
  };
  action(m.back, "Back");
  action(m.appearance, "Appearance");
  const char *orientation = layout.wide ? "Landscape" : "Portrait";
#ifdef BUDDY_ES8311
  if (m.mic.width) {
    auto compactSetting = [](const MenuButton &b, const char *label,
                             const char *value) {
      box(b.x, b.y, b.width, 41, ui.panel);
      text(label, b.x + b.width / 2, b.y + 11, ui.foreground, bodyFont);
      text(value, b.x + b.width / 2, b.y + 30, ui.dim);
    };
    compactSetting(m.rotate, "Rotate", orientation);
    compactSetting(m.mic, "Mic wake", micWake::label(micLevel));
  } else
#endif
    setting(m.rotate, "Rotate", orientation);
  setting(m.invert, "Invert colors", inverted ? "On" : "Off");
  action(m.dimmer, "-");
  action(m.brighter, "+");
  text("Brightness", mid, m.dimmer.y + 10, ui.dim);
  text(String(brightness) + "%", mid, m.dimmer.y + 30, ui.foreground, bodyFont);
  action(m.sleep, "Sleep");
  action(m.pairing, "Pairing");
}

void drawDashboard() {
  box(5, 3, 56, 28, ui.panel, 7);
  mark(18, 17, 8, 0, ui.foreground);
  text("ORC", 30, 17, ui.foreground, 2, ML_DATUM);
  bool compactBar = layout.wide && page != Home;
  if (!compactBar) {
    canvas.fillCircle(70, 17, 3, connected ? ui.success : ui.dim);
    text(connected ? linkName(active) : "Offline", 97, 17, ui.dim);
  }
#ifdef BUDDY_BATTERY
  float voltage = analogReadMilliVolts(PIN_BAT_ADC) * 0.002f;
  if (!compactBar && voltage > 3 && voltage < 4.35)
    text(String(voltage, 2) + "V", layout.width() - 90, 17, ui.dim);
#endif
  if (sound::ready)
    text(muted ? "Muted" : "Sound", layout.width() - 11, 17,
         muted ? ui.dim : ui.success, 2, MR_DATUM);
  if (page == Sessions)
    recentSessions();
  else if (page == SessionDetail)
    sessionDetails();
  else if (page == Home)
    home();
  else
    details();
  if (waiting) {
    int y = layout.height() / 2;
    box(layout.half() - 109, y - 35, 218, 70, ui.panel);
    text(frameTime - lastTap < 2500 ? "Sending..." : "Waiting for ORC",
         layout.half(), y - 12, ui.progress, 4);
    text("No need to tap again", layout.half(), y + 14, ui.foreground);
    box(layout.half() - 88 + int((frameTime - lastTap) / 10 % 135), y + 27, 42,
        3, ui.progress, 1);
  } else if (toast.length()) {
    if (frameTime - toastAt < 2000) {
      box(layout.half() - 104, layout.height() / 2 - 25, 208, 50, ui.progress);
      text(toast, layout.half(), layout.height() / 2, ui.onAccent);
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
  text("Firmware update", half, 28, ui.foreground, 4);
  text(board::name, half, 61, ui.foreground, bodyFont);
  if (ota::writing()) {
    text(String(ota::percent()) + "%", half, nav / 2 + 20, ui.progress, 4);
    text("Keep power connected", half, nav, ui.foreground);
    return;
  }
  const uint32_t elapsed = frameTime - trustSince;
  const auto left = ota::approvalSecondsLeft(frameTime);
  text("Match code  /  " + String(left) + "s", half, nav / 2 + 2, ui.dim);
  text(ota::fingerprint(), half, nav / 2 + 36, ui.foreground, 4);
  button("Cancel", 10, nav, half - 13);
  const bool held = down && startX >= half + 3 &&
                    startX < layout.width() - 10 && startY >= nav &&
                    startY < nav + 41;
  const bool ready = held && frameTime - pressed >= 1000 && elapsed >= 1200;
  button(ready ? "Release" : "Install 1s", half + 3, nav, half - 13,
         ui.progress);
  if (held) {
    const uint32_t duration = frameTime - pressed;
    canvas.fillRect(half + 9, nav + 36,
                    (half - 25) * std::min<uint32_t>(1000, duration) / 1000, 3,
                    ui.onAccent);
  }
}

void draw() {
  frameTime = millis();
  const int rows = layout.height() / board::displayStrips;
  for (int top = 0; top < layout.height(); top += rows) {
    canvas.setViewport(0, 0, layout.width(), rows);
    canvas.fillSprite(ui.bg);
    canvas.setViewport(0, -top, layout.width(), layout.height());
    if (ota::active())
      drawUpdate();
    else if (saver)
      screensaver();
    else if (menuOpen)
      drawSettings();
    else if (page == Providers)
      providerList();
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
  if (ota::active())
    ota::promptDrawn();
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
void backlight() {
  const int level = ota::active() ? std::max(40, brightness) : brightness;
  ledcWrite(0, sleeping ? 0 : (level * 255 + 50) / 100);
}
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
#ifdef BUDDY_DEEP_SLEEP
bool canPowerDown() {
  // A cold start would lose the in-memory replay guard for pending decisions.
  if (waiting || down || ota::active() || trustPage != Closed)
    return false;
  for (const auto &id : submitted)
    if (id.length())
      return false;
  return true;
}

void enterDeepSleep() {
  // Allow a queued radio control acknowledgement to leave before teardown.
  delay(200);
  stopLinksForSleep();
  sound::powerDown();
  lcd.writecommand(TFT_DISPOFF);
  lcd.writecommand(ILI9341_SLPIN);
  ledcDetachPin(TFT_BL);
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, LOW);
  // Keep touch reset deasserted, the amplifier disabled and the panel dark.
  gpio_hold_en(gpio_num_t(PIN_TOUCH_RST));
  gpio_hold_en(gpio_num_t(sound::amplifierPin));
  gpio_hold_en(gpio_num_t(TFT_BL));
  gpio_deep_sleep_hold_en();
  esp_deep_sleep_start();
}
#endif
bool setSleeping(bool value) {
#ifdef BUDDY_DEEP_SLEEP
  if (value && (!canPowerDown() || !hasTouch || !touch::armWake()))
    return false;
#endif
  saver = false;
  lastInteraction = millis();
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
  return true;
}
bool setTheme(Theme choice) {
  if (choice == themeChoice)
    return true;
  if (!displayPrefs.putUChar("theme", uint8_t(choice)))
    return false;
  themeChoice = choice;
  applyTheme(choice == Theme::Follow ? workspaceTheme : choice);
  dirty = true;
  return true;
}
void settingsTap(int x, int y) {
  const auto m = settingsLayout();
  if (m.back.contains(x, y)) {
    if (choosingTheme)
      choosingTheme = false;
    else
      menuOpen = false;
  } else if (choosingTheme) {
    for (int i = 0; i < appearance::count; ++i) {
      if (!appearance::option(layout.wide, i).contains(x, y))
        continue;
      if (!setTheme(Theme(i))) {
        menuOpen = choosingTheme = false;
        message("Save failed");
      }
      return;
    }
  } else if (m.appearance.contains(x, y)) {
    choosingTheme = true;
  } else if (m.rotate.contains(x, y)) {
    rotateDisplay(!layout.wide);
#ifdef BUDDY_ES8311
  } else if (m.mic.contains(x, y)) {
    auto next = micWake::next(micLevel);
    if (displayPrefs.putUChar("micWake", uint8_t(next)))
      micLevel = next;
    else {
      menuOpen = false;
      message("Save failed");
    }
#endif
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
    if (!setSleeping(true)) {
      menuOpen = false;
      message("Sleep unavailable");
    }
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
  if (!strcmp(field, "theme") && v.is<const char *>()) {
    Theme choice;
    return appearance::parse(v.as<const char *>(), choice) && setTheme(choice);
  }
  if (!strcmp(field, "brightness") && v.is<int>())
    return setBrightness(v.as<int>());
  if (!strcmp(field, "sleep") && v.is<bool>())
    return setSleeping(v.as<bool>());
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
      if (!ota::active())
        backlight();
    }
    return;
  }
  if (page == Providers && !menuOpen) {
    if (x < 10 || x >= layout.width() - 10)
      return;
    int nav = layout.nav(), step = layout.wide ? 49 : 63;
    if (y >= nav && y < nav + 41) {
      if (x < layout.half() - 3)
        page = Home;
      else if (x >= layout.half() + 3 && quotas().size() > 3)
        providerStart =
            providerStart + 3 < int(quotas().size()) ? providerStart + 3 : 0;
    } else if (y >= 38 && y < 38 + 3 * step && (y - 38) % step < step - 5 &&
               x >= 10 && x < layout.width() - 10) {
      int i = providerStart + (y - 38) / step;
      if (i < int(quotas().size())) {
        String key = quotaKey(i);
        if (savedQuota != key && !displayPrefs.putString("quota", key))
          message("Save failed");
        else {
          savedQuota = key;
          quotaIndex = i;
        }
        page = Home;
      }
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
  if (uncertain && (page == Inbox || page == Activity || page == Confirm) &&
      onAction &&
      (page == Activity ? news()[notice]["id"] : tasks()[item]["id"]) ==
          pendingId) {
    message("Verify in ORC");
    return;
  }
  if (page == Sessions || page == SessionDetail) {
    RecentLayout list{layout.wide};
    const int count = sessionsList().size();
    if (page == Sessions) {
      int index = list.rowAt(x, y, recentPage, count);
      if (index >= 0) {
        sessionIndex = index;
        selectedSession = sessionsList()[index]["id"] | "";
        page = SessionDetail;
        return;
      }
    }
    if (y < nav || y >= nav + 41 || x < 10 || x >= layout.width() - 10)
      return;
    if (x < layout.prevX() - 6) {
      if (page == SessionDetail) {
        recentPage = sessionIndex / list.perPage;
        page = Sessions;
      } else
        page = Home;
    } else if (page == Sessions) {
      if (x >= layout.prevX() && x < layout.nextX() - 6 && recentPage > 0)
        --recentPage;
      if (x >= layout.nextX() && recentPage + 1 < list.pages(count))
        ++recentPage;
    } else {
      int linked = sessionRequest();
      if (linked >= 0 && x >= layout.prevX()) {
        item = linked;
        choice = 0;
        restartReview();
        page = Inbox;
      } else if (linked < 0 && x >= layout.nextX())
        page = Home;
    }
    return;
  }
  if (page == Home) {
    if (x < 10 || x >= layout.width() - 10)
      return;
    if (y >= 37 && y < summaryTop() && quotas().size() > 1) {
      providerStart = (quotaIndex / 3) * 3;
      page = Providers;
      return;
    }
    if (y >= summaryTop() && y < nav && sessionsList().size()) {
      recentPage = 0;
      page = Sessions;
      return;
    }
    if (y >= nav && y < nav + 41) {
      int split = layout.width() * 44 / 100;
      if (x >= split - 3 && x < split + 3)
        return;
      page = x < split ? Inbox : Activity;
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
      int linked = linkedRequest();
      if (linked >= 0) {
        item = linked;
        choice = 0;
        page = Inbox;
        restartReview();
        return;
      }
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
bool canChangeComputer() {
  return !waiting && !down && !ota::active() && page != Confirm &&
         page != Inbox && page != Activity &&
         (trustPage == Closed || trustPage == List) &&
         (!connected || active != USB);
}
void linkEnded(Link link) {
  if (connected && active == link) {
    clearFeed();
    down = false;
    safe = false;
    requestCopy = "";
  }
}
static bool autoUpdateReady(Link link) {
#ifdef BUDDY_BENCH
  return false;
#else
  const int pc = inboundComputer();
  if (!firmware::configured || link == USB || !connected || active != link ||
      displayedComputer != pc || pc != connectedComputer() ||
      !trust::autoUpdates(pc) || !hasTouch || !sound::ready || page != Home ||
      sleeping || menuOpen || waiting || down || uncertain ||
      trustPage != Closed || ota::active() ||
      !firmware::idleHome(millis(), lastInteraction, received, idle.busy))
    return false;
  for (const auto &id : submitted)
    if (id.length())
      return false;
#ifdef BUDDY_BATTERY
  const bool usb = Serial.isPlugged();
  int mv = 0;
  if (!usb) {
    for (int i = 0; i < 8; ++i)
      mv += analogReadMilliVolts(PIN_BAT_ADC);
  }
  return firmware::hasPower(usb, mv / 4);
#else
  return true;
#endif
#endif
}
static void handleMessage(Link link) {
  auto d = incoming->as<JsonObjectConst>();
  if (link != USB && !acceptsControl() && d["cmd"] != "status")
    return;
  const bool automatic = d["cmd"] == "auto_update";
  if (automatic || d["cmd"] == "update") {
    const bool ready = automatic ? autoUpdateReady(link)
                                 : page == Home && !connected && !sleeping &&
                                       !menuOpen && !waiting && !down &&
                                       trustPage == Closed;
    if (ready && ota::offer(d, link, automatic)) {
      saver = false;
      lastInteraction = millis();
      trustSince = lastInteraction;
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
#ifdef BUDDY_DEEP_SLEEP
    if (ok && sleeping) {
      reply(link, R"({"ack":"control","ok":true,"deep_sleep":true})");
      return;
    }
#endif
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
    StaticJsonDocument<2304> s;
    s["ack"] = "status";
    if (link == USB && d["probe"].is<uint32_t>())
      s["probe"] = d["probe"].as<uint32_t>();
    s["ok"] = true;
    s["board"] = board::name;
    s["ota_size"] = ota::capacity();
    s["ota_prompt_ack"] = true;
    s["ota_approval_s"] = ota::approvalSeconds;
    s["firmware_id"] = firmware::id;
    s["auto_update"] = firmware::configured && link != USB &&
                       trust::autoUpdates(inboundComputer());
    s["ota_attempt"] = trust::attemptedRelease();
    char elfHash[65] = {};
    esp_ota_get_app_elf_sha256(elfHash, sizeof(elfHash));
    s["app_elf_sha256"] = elfHash;
    s["app_slot"] = esp_ota_get_running_partition()->label;
    s["updating"] = ota::active();
    s["inverted"] = inverted;
    s["wireless"] = true;
    s["wifi"] = true;
    s["ble_active"] = bluetoothActive();
    s["wifi_active"] = wifiActive();
    s["link_mode"] = int(connectionMode());
    s["wifi_saved"] = networkSaved();
    s["concurrent_radios"] = false;
    s["auto_link"] = board::automaticLinks;
#ifndef BOARD_HAS_PSRAM
    s["ble_chunk"] = bleChunk;
#endif
    s["touch"] = hasTouch;
    s["audio"] = sound::ready;
    s["muted"] = muted;
    s["volume"] = sound::volume;
    s["brightness"] = brightness;
    s["theme"] = appearance::key(themeChoice);
    s["effective_theme"] = appearance::key(currentTheme);
    s["appearance_open"] = menuOpen && choosingTheme;
    s["sleeping"] = sleeping;
    s["saver"] = saver;
    s["battery_sleep"] = false; // Legacy display-only automatic sleep.
#ifdef BUDDY_BATTERY
    s["usb_host"] = Serial.isPlugged();
#endif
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
    s["active_pc"] = connectedComputer();
    s["pending_pc"] = pendingComputer();
    if (link == USB) {
      int pc = connectedComputer();
      s["named_pc"] = pc >= 0 && trust::nameAt(pc) != "USB computer";
      s["plans"] = quotas().size();
      if (quotaIndex < int(quotas().size())) {
        s["usage_pct"] = quotas()[quotaIndex]["used"];
        s["usage_brand"] = providerBrand(quotaIndex);
      }
      s["sessions"] = sessionsList().size();
      s["session_pages"] =
          RecentLayout{layout.wide}.pages(sessionsList().size());
      s["working"] = (*state)["sessions"]["working"];
      s["needs_user"] = (*state)["sessions"]["waiting"];
      s["tokens_today"] = (*state)["tokens_today"];
      s["daily_label"] = tokenText((*state)["tokens_today"]);
      if (sessionsList().size()) {
        auto row = sessionsList()[0];
        s["session_tokens"] = row["tokens"];
        s["session_label"] = tokenText(row["tokens"]);
        s["cached_tokens"] = row["cached"];
        s["cached_label"] = tokenText(row["cached"]);
        s["cache_heading"] = cacheHeading(row);
        s["cache_hint"] = cacheHint(row);
        s["cache_age"] = cacheAge(row);
        int measured = 0;
        for (auto entry : sessionsList())
          if (entry["cached"].is<uint64_t>())
            ++measured;
        s["cache_rows"] = measured;
        s["focus_state"] = row["state"];
        s["focus_title_len"] = strlen(row["name"] | "");
      }
      s["requests"] = tasks().size();
      s["notifications"] = news().size();
    }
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
#ifdef BUDDY_DEEP_SLEEP
  if (sleeping)
    return false; // Sleep was acknowledged earlier in this poll.
#endif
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
  int source = link == USB && !board::automaticLinks ? -1 : inboundComputer();
  bool changed = !connected || active != link || displayedComputer != source;
  bool wasAlert = connected && (*state)["mood"] == "attention";
  String oldValue = reviewedItem(state->as<JsonObjectConst>());
  // A standby or malformed peer cannot overwrite an active review.
  auto *next = state;
#ifdef BOARD_HAS_PSRAM
  next = staging;
#endif
  auto error = deserializeJson(*next, line, depth);
  auto d = next->as<JsonObjectConst>();
  if (error || d["v"] != 1 || !d["sessions"].is<JsonObjectConst>() ||
      !d["needs_you"].is<JsonArrayConst>() ||
      !d["recent"].is<JsonArrayConst>() || !d["mood"].is<const char *>() ||
      d.containsKey("cmd") || d.containsKey("ack")) {
#ifndef BOARD_HAS_PSRAM
    clearFeed();
    restartReview();
    down = false;
#endif
    return false;
  }
  if (source >= 0)
    trust::learnComputerName(source, d["computer"] | "");
#ifdef BOARD_HAS_PSRAM
  if (!acceptFeed(link) ||
      (changed && connected && (waiting || down || page == Confirm))) {
    standbyFeed();
    reply(link, "{\"ack\":\"snapshot\",\"ok\":true,\"standby\":true}");
    return false;
  }
  staging = state;
  state = next;
#endif
  commitFeed(link);
  // Standby bridges must never recolor the displayed computer's feed.
  workspaceTheme = appearance::resolve(Theme::Follow, d["theme"] | "");
  if (themeChoice == Theme::Follow && currentTheme != workspaceTheme)
    applyTheme(workspaceTheme);
  if (changed) {
    if (displayedComputer != source) {
      for (auto &id : submitted)
        id = "";
      pendingId = "";
      uncertain = false;
      requestCopy = "";
      restartReview();
      sessionIndex = item = notice = choice = 0;
      if (connected) {
        page = Home;
        down = false;
      }
    }
    displayedComputer = source;
  }
  if (page == Sessions || page == SessionDetail) {
    // Never reinterpret a touch when a refresh reorders or replaces rows.
    if (down)
      startY = -100;
    if (page == SessionDetail) {
      int nextIndex = -1;
      for (int i = 0; i < int(sessionsList().size()); ++i)
        if (selectedSession.length() &&
            sessionsList()[i]["id"] == selectedSession) {
          nextIndex = i;
          break;
        }
      if (nextIndex < 0) {
        page = Sessions;
        message("Sessions updated");
      } else
        sessionIndex = nextIndex;
    }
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
  quotaIndex = 0;
  bool foundProvider = false;
  for (int i = 0; i < int(quotas().size()); i++) {
    if (quotaKey(i) == savedQuota) {
      quotaIndex = i;
      break;
    }
    // A signed-out account has no windows. Follow it after sign-in.
    if (!foundProvider &&
        savedQuota.startsWith(String(quotas()[i]["provider"] | "") + "|")) {
      quotaIndex = i;
      foundProvider = true;
    }
  }
  active = link;
  received = millis();
  connected = true;
  dirty = true;
  uint32_t latest = d["latest"] | 0U, stamp = d["t"] | 0U;
  bool busy = (d["sessions"]["working"] | 0) > 0 ||
              (d["sessions"]["waiting"] | 0) > 0 || tasks().size() ||
              (d["unread"] | 0) > 0;
  idle.observe(received, busy, stamp, latest);
  if (saver && !idle.canAnimate(received, lastInteraction)) {
    down = false;
    saver = false;
  }
#ifndef BUDDY_DEEP_SLEEP
  if (alert && sleeping)
    setSleeping(false);
#endif
  if (alert && !muted)
    sound::chime();
  if (autoUpdateReady(link))
    reply(link, "{\"ack\":\"snapshot\",\"ok\":true,\"auto_update\":true}");
  else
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
#ifdef BUDDY_DEEP_SLEEP
  gpio_deep_sleep_hold_dis();
  gpio_hold_dis(gpio_num_t(TFT_BL));
  gpio_hold_dis(gpio_num_t(PIN_TOUCH_RST));
  pinMode(sound::amplifierPin, OUTPUT);
  sound::enableAmplifier(false);
  gpio_hold_dis(gpio_num_t(sound::amplifierPin));
#endif
  actionSeq = esp_random();
  Serial.setRxBufferSize(4096);
  Serial.setTxBufferSize(board::serialTxBytes);
  Serial.begin(115200);
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, LOW);
  lcd.init();
  displayPrefs.begin("buddy-display", false);
#ifdef BUDDY_ES8311
  micLevel = micWake::fromSaved(displayPrefs.getUChar("micWake", 0));
#endif
  int savedBrightness =
      displayPrefs.getUChar("brightness", board::defaultBrightness);
  if (savedBrightness >= 1 && savedBrightness <= 100)
    brightness = savedBrightness;
  const uint8_t savedTheme = displayPrefs.getUChar("theme", 0);
  if (savedTheme < appearance::count)
    themeChoice = Theme(savedTheme);
  savedQuota = displayPrefs.getString("quota", "");
  inverted = displayPrefs.getBool("inverted", board::defaultInverted);
  lcd.invertDisplay(inverted);
  // On the classic ESP32 initialize the controller first, then allocate the
  // contiguous frame and both JSON pools before the smaller sprite.
#ifndef BOARD_HAS_PSRAM
  bool linksReady = beginLinks() && beginFrames();
#endif
  state = new DynamicJsonDocument(board::jsonCapacity);
#ifdef BOARD_HAS_PSRAM
  staging = new DynamicJsonDocument(board::jsonCapacity);
#endif
  incoming = new DynamicJsonDocument(1024);
  bool displayReady =
      state->capacity() && incoming->capacity() && beginDisplay();
#ifdef BOARD_HAS_PSRAM
  bool linksReady = displayReady && beginLinks();
#endif
#ifdef BOARD_HAS_PSRAM
  displayReady = displayReady && staging->capacity();
#endif
  if (!linksReady || !displayReady) {
    ota::confirmBoot(false);
    if (!board::automaticLinks && !bluetoothActive() && networkSaved())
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
    backlight();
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
  if ((trustPage == List || trustPage == Forget || trustPage == Manage ||
       trustPage == Connection) &&
      now - trustSince > 90000)
    trustScreen(Closed);
  if (connected && now - received > 30000)
    clearFeed();
  if (waiting && (now - lastTap > 30000 || !connected)) {
    waiting = false;
    uncertain = true;
    message("Verify in ORC");
  }
#ifdef BUDDY_DEEP_SLEEP
  // A USB data host keeps the dashboard visible. Charge-only cables
  // cannot be distinguished from a charged battery.
  idle.observeUsb(now, Serial.isPlugged());
  if (saver && !idle.canAnimate(now, lastInteraction)) {
    saver = false;
    if (down)
      startY = -100;
    dirty = true;
  }
#endif
  const bool idleScreen =
      !down && !ota::active() && !waiting && trustPage == Closed && !sleeping;
  if (idleScreen && !menuOpen && page == Home &&
      (connected || board::offlineSaver) && !saver &&
      idle.canAnimate(now, lastInteraction)) {
    saver = true;
    dirty = true;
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
    lastInteraction = now;
    if (saver) {
      saver = false;
      dirty = true;
    } else if (sleeping)
      setSleeping(false);
    else if (startY >= 0 && now - pressed >= 25)
      tap(startX, startY, now - pressed);
  }
#ifdef BUDDY_ES8311
  const bool listen =
      saver && !ota::active() && !down && trustPage == Closed && !waiting;
  if (sound::pollMic(listen ? micLevel : micWake::Level::Off))
    setSleeping(false);
#endif
#ifdef BUDDY_DEEP_SLEEP
  // Process touches and sound before the hour boundary.
  if (!sleeping && idle.canSleep(millis(), lastInteraction) && canPowerDown() &&
      !setSleeping(true)) {
    setSleeping(false);
    message("Sleep unavailable");
  }
  if (sleeping)
    enterDeepSleep();
#endif
  if (!sleeping &&
      (dirty || now - drawn >= (saver || down || toast.length() ? 75 : 1000)))
    draw();
  delay(5);
}
