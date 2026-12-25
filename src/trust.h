#pragma once
#include <Arduino.h>
#include <Preferences.h>

namespace trust {
constexpr int capacity = 4;
void begin(Preferences &store);
const uint8_t *keyAt(int index);
String nameAt(int index);
void learnComputerName(int index, const char *name);
int freeSlot();
bool forget(int index);
bool autoUpdates(int index);
bool setAutoUpdates(int index, bool allow);
uint32_t attemptedRelease();
bool recordAttempt(uint32_t release);
bool recover(const uint8_t *key);
void cancel();
String process(const String &line, const String &challenge);
String name();
String code();
bool accept();
} // namespace trust
