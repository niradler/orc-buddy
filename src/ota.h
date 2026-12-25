#pragma once
#include "link.h"
#include "ota_timing.h"

namespace ota {
bool active();
bool writing();
bool accepts(Link link);
uint32_t capacity();
String fingerprint();
unsigned percent();
bool offer(JsonObjectConst request, Link link, bool automatic = false);
void promptDrawn();
uint32_t approvalSecondsLeft(uint32_t now);
void decide(bool allow);
void receive(Link link, const uint8_t *data, size_t size);
void disconnected(Link link);
void poll();
void confirmBoot(bool healthy);
} // namespace ota
