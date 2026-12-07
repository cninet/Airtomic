// PC unit test for the OTA confirm/rollback decision (E6, TC-F05). No board needed.
//   g++ -std=c++17 -Wall -Wextra -Werror -Iairtomic/src/gateway airtomic/test/test_ota_rollback.cpp -o test_ota.exe && ./test_ota.exe
#include <cassert>
#include <cstdio>

#include "ota_update.h"

int main() {
  const uint32_t healthy = kOtaHealthyWifiMs;
  const uint32_t deadline = kOtaRollbackDeadlineMs;

  // Just booted, no Wi-Fi yet: keep waiting.
  assert(otaVerdict(false, 0, 5000) == OtaVerdict::Wait);
  // Wi-Fi up but not long enough yet: keep waiting.
  assert(otaVerdict(true, healthy - 1, 40000) == OtaVerdict::Wait);
  // Wi-Fi up for exactly the healthy time: confirm.
  assert(otaVerdict(true, healthy, 40000) == OtaVerdict::Confirm);
  // Wi-Fi never came up and the deadline passed: roll back.
  assert(otaVerdict(false, 0, deadline) == OtaVerdict::RollBack);
  // One ms before the deadline without Wi-Fi: still waiting.
  assert(otaVerdict(false, 0, deadline - 1) == OtaVerdict::Wait);
  // Wi-Fi flapped and only just reconnected at the deadline: roll back (not healthy).
  assert(otaVerdict(true, 1000, deadline) == OtaVerdict::RollBack);
  // Both limits reached at once: healthy wins, never roll back a working image.
  assert(otaVerdict(true, healthy, deadline + 5000) == OtaVerdict::Confirm);
  // "Wi-Fi up for" is ignored while Wi-Fi is down (stale value must not confirm).
  assert(otaVerdict(false, healthy, 60000) == OtaVerdict::Wait);

  std::puts("All 8 OTA rollback decision tests passed!");
  return 0;
}
