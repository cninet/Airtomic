#pragma once

#include "messages.h"

struct AiTelemetry {
  const char *state;  // "AWAKE" | "SLEEPING" | "ABSENT"
  float conf;         // 0.00 .. 0.99
  bool acOn;
  bool lightOn;
  int rssi;           // BLE RSSI dBm (-127 when BLE scanner is disabled)
};

struct RemoteOffCommand {
  bool turnOffAc = false;
  bool turnOffLight = false;
};

bool cloudConfigured();
const char *cloudWifiSsid();
const char *cloudWifiPassword();

// Reuse the same historyId when retrying a reading after a failed upload.
// A negative lightRaw or pir marks an unavailable reading.
bool publishToFirebase(const NodeMsg &reading,
                       const char *historyId,
                       int lightRaw,
                       int pir,
                       const AiTelemetry &ai,
                       int64_t rxEpochMs);  // NTP time the reading arrived over ESP-NOW, 0 = clock not synced

// Reads pending "OFF" commands under /cmd/<nodeId>. Returns false on network/auth/parse error.
bool pollRemoteOffCommands(const char *nodeId, RemoteOffCommand &outCmd);

// Deletes /cmd/<nodeId>/<target> ("ac" or "light") after the command has been accepted.
bool clearRemoteOffCommand(const char *nodeId, const char *target);
