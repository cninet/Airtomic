// PC unit tests for OTA rollback decision, Wi-Fi timer, and E-Stop guard (E6, TC-F05). No board needed.
//   g++ -std=c++17 -Wall -Wextra -Werror -Iairtomic/src/gateway airtomic/test/test_ota_rollback.cpp -o test_ota.exe && ./test_ota.exe
#include <cassert>
#include <cstdio>

#include "ota_update.h"

int main() {
  const uint32_t healthy = kOtaHealthyWifiMs;
  const uint32_t deadline = kOtaRollbackDeadlineMs;

  // --- Rollback / confirm verdict ---
  // 1. Just booted, no Wi-Fi yet: keep waiting.
  assert(otaVerdict(false, 0, 5000) == OtaVerdict::Wait);
  // 2. Wi-Fi up but not long enough yet: keep waiting.
  assert(otaVerdict(true, healthy - 1, 40000) == OtaVerdict::Wait);
  // 3. Wi-Fi up for exactly the healthy time: confirm.
  assert(otaVerdict(true, healthy, 40000) == OtaVerdict::Confirm);
  // 4. Wi-Fi never came up and the deadline passed: roll back.
  assert(otaVerdict(false, 0, deadline) == OtaVerdict::RollBack);
  // 5. One ms before the deadline without Wi-Fi: still waiting.
  assert(otaVerdict(false, 0, deadline - 1) == OtaVerdict::Wait);
  // 6. Wi-Fi flapped and only just reconnected at the deadline: roll back (not healthy).
  assert(otaVerdict(true, 1000, deadline) == OtaVerdict::RollBack);
  // 7. Both limits reached at once: healthy wins, never roll back a working image.
  assert(otaVerdict(true, healthy, deadline + 5000) == OtaVerdict::Confirm);
  // 8. "Wi-Fi up for" is ignored while Wi-Fi is down (stale value must not confirm).
  assert(otaVerdict(false, healthy, 60000) == OtaVerdict::Wait);
  // 9. Image built with OTA disabled (empty OTA_PASSWORD) must not confirm, so it cannot lock out OTA.
  assert(otaVerdict(true, healthy, 60000, false) == OtaVerdict::Wait);
  // 10. Image built with OTA disabled rolls back at the deadline even if Wi-Fi is up.
  assert(otaVerdict(true, healthy, deadline, false) == OtaVerdict::RollBack);

  // --- Wi-Fi uptime timer ---
  // 11. Safe at nowMs == 0 (no underflow to UINT32_MAX).
  OtaWifiTimer timer;
  assert(timer.update(true, 0) == 0);
  assert(timer.update(true, healthy - 1) == healthy - 1);
  assert(timer.update(true, healthy) == healthy);
  // 12. Wi-Fi drop resets the continuous timer; reconnect restarts from zero.
  assert(timer.update(false, healthy + 1000) == 0);
  assert(timer.update(true, healthy + 2000) == 0);
  assert(timer.update(true, healthy + 2500) == 500);
  // 13. Unsigned wraparound across UINT32_MAX stays accurate.
  OtaWifiTimer wrapTimer;
  assert(wrapTimer.update(true, 0xFFFFFFF0U) == 0);
  assert(wrapTimer.update(true, 0x00000010U) == 32);

  // --- E-Stop guard around ArduinoOTA callbacks ---
  // 14. Error without onStart (e.g. OTA_AUTH_ERROR / OTA_BEGIN_ERROR) must not touch E-Stop.
  OtaEstopGuard guard;
  bool restore = true;
  assert(!guard.onError(restore));
  // 15. Mid-flash error restores previous E-Stop once; duplicate onError is ignored.
  guard.onStart(false);
  assert(guard.onError(restore) && restore == false);
  assert(!guard.onError(restore));
  // 16. Preserves manual E-Stop if engaged before OTA, and clears guard after onEnd.
  guard.onStart(true);
  assert(guard.onError(restore) && restore == true);
  guard.onStart(false);
  guard.onEnd();
  assert(!guard.onError(restore));

  std::puts("All 16 OTA unit tests passed!");
  return 0;
}
