#pragma once
#include "link_policy.h"
#include <Arduino.h>
#include <ArduinoJson.h>
enum Link { USB, BLE, WIFI };
const char *linkName(Link link);
void receiveLine(const String &line, Link link);
void linkEnded(Link link);
// Returns true only if the parser retained the input as the new snapshot.
bool receiveBufferedLine(char *line, Link link);
#ifndef BOARD_HAS_PSRAM
constexpr size_t bleChunk = 1024;
bool beginFrames();
void pollUsb();
void clearFragments();
void receiveRadioFrame(const uint8_t *data, size_t size, Link link);
#endif
bool beginLinks();
void stopLinksForSleep();
bool bluetoothActive();
bool wifiActive();
LinkMode connectionMode();
bool chooseConnection(LinkMode mode);
bool networkSaved();
bool switchRadio();
void pollLinks();
void reply(Link link, const String &line);
bool pairDevice(JsonObjectConst config);
String stationAddress();
bool configureNetwork(JsonObjectConst config);

void openPairing();
bool pairingOpen();
bool decidePairing(bool allow);
bool revokeComputer(int index);
int connectedComputer();

int pendingComputer();
void selectComputer(int index);
const char *computerTransport(int index);
int inboundComputer();
bool acceptFeed(Link link);
void commitFeed(Link link);

void standbyFeed();
bool canChangeComputer();
bool acceptsControl();
