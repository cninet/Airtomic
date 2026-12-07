#pragma once

#include <stdint.h>

// E6: password-protected ArduinoOTA + rollback. Call from loop() every iteration.
// Starts OTA once Wi-Fi is up; confirms a freshly OTA'd image once it has had Wi-Fi for 30 s,
// otherwise rolls back to the previous image after 3 min.
void otaLoop(uint32_t nowMs);

// "Healthy" = Wi-Fi stayed up this long, i.e. the new image can still receive the next OTA.
constexpr uint32_t kOtaHealthyWifiMs = 30UL * 1000;
// Not healthy by this time after boot -> mark invalid and boot the previous image.
// ponytail: health = Wi-Fi only; add "first Firebase write OK" if a bad cloud build must roll back too.
constexpr uint32_t kOtaRollbackDeadlineMs = 3UL * 60 * 1000;

enum class OtaVerdict : uint8_t { Wait, Confirm, RollBack };

// Pure decision for an image still in PENDING_VERIFY (unit-tested on PC:
// airtomic/test/test_ota_rollback.cpp). Healthy wins if both limits are reached.
inline OtaVerdict otaVerdict(bool wifiUp, uint32_t wifiUpForMs, uint32_t uptimeMs) {
  if (wifiUp && wifiUpForMs >= kOtaHealthyWifiMs) return OtaVerdict::Confirm;
  if (uptimeMs >= kOtaRollbackDeadlineMs) return OtaVerdict::RollBack;
  return OtaVerdict::Wait;
}
