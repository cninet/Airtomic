#pragma once

#include "messages.h"

struct AiTelemetry {
  const char *state;  // "AWAKE" | "SLEEPING" | "ABSENT"
  float conf;         // 0.00 .. 0.99
  bool acOn;
  bool lightOn;
  int rssi;           // BLE RSSI dBm (-127 when BLE scanner is disabled)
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
                       const AiTelemetry &ai);
