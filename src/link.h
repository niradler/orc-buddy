#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
enum Link { USB, BLE, WIFI };
const char *linkName(Link link);
void receiveLine(const String &line, Link link);
void linkEnded(Link link);
// Returns true only if the parser retained the input as the new snapshot.
bool receiveUsbLine(char *line);
bool beginLinks();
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
