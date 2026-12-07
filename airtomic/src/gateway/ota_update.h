#pragma once

#include <stdint.h>

// E6: password-protected ArduinoOTA + rollback. Call from loop() every iteration.
// Confirms a freshly OTA'd image once it has had Wi-Fi for 30 s (with OTA enabled),
// otherwise rolls back to the previous image after 3 min. Starts ArduinoOTA only once
// the running image is confirmed so the fallback partition is never overwritten first.
void otaLoop(uint32_t nowMs);

// "Healthy" = Wi-Fi stayed up this long while OTA is enabled, so the new image can
// still receive the next OTA.
constexpr uint32_t kOtaHealthyWifiMs = 30UL * 1000;
// Not healthy by this time after boot -> mark invalid and boot the previous image.
// ponytail: health = Wi-Fi + OTA enabled; add "first Firebase write OK" if a bad cloud build must roll back too.
constexpr uint32_t kOtaRollbackDeadlineMs = 3UL * 60 * 1000;

enum class OtaVerdict : uint8_t { Wait, Confirm, RollBack };

// Pure decision for an image still in PENDING_VERIFY (unit-tested on PC:
// airtomic/test/test_ota_rollback.cpp). Healthy wins if both limits are reached.
inline OtaVerdict otaVerdict(bool wifiUp, uint32_t wifiUpForMs, uint32_t uptimeMs,
                             bool otaEnabled = true) {
  if (otaEnabled && wifiUp && wifiUpForMs >= kOtaHealthyWifiMs) return OtaVerdict::Confirm;
  if (uptimeMs >= kOtaRollbackDeadlineMs) return OtaVerdict::RollBack;
  return OtaVerdict::Wait;
}

// Tracks continuous Wi-Fi uptime without a magic 0 sentinel (safe at nowMs == 0 and wraparound).
struct OtaWifiTimer {
  bool wasUp = false;
  uint32_t upSinceMs = 0;

  uint32_t update(bool wifiUp, uint32_t nowMs) {
    if (!wifiUp) {
      wasUp = false;
      return 0;
    }
    if (!wasUp) {
      wasUp = true;
      upSinceMs = nowMs;
    }
    return nowMs - upSinceMs;
  }
};

// Tracks whether OTA itself engaged E-Stop so an error before onStart() (e.g. wrong password)
// never clears a user's manual E-Stop, and duplicate onError() callbacks are ignored.
struct OtaEstopGuard {
  bool active = false;
  bool previousEstop = false;

  void onStart(bool currentlyStopped) {
    previousEstop = currentlyStopped;
    active = true;
  }

  void onEnd() { active = false; }

  bool onError(bool &outRestoreState) {
    if (!active) return false;
    active = false;
    outRestoreState = previousEstop;
    return true;
  }
};
