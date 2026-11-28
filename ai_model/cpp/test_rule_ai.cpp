#include "AirtomicRuleAI.h"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace airtomic_ai;

namespace {

SensorInput makeSample(uint64_t tMs, int8_t pir, float distCm, int8_t vib, int16_t lightRaw,
                       bool bleEnabled = false, int16_t rssi = -127, float tempC = 25.0f,
                       float humPct = 55.0f, float lux = -1.0f) {
  SensorInput s;
  s.timestampMs = tMs;
  s.tempC = tempC;
  s.humPct = humPct;
  s.vib = vib;
  s.distCm = distCm;
  s.pir = pir;
  s.lightRaw = lightRaw;
  s.lux = lux;
  s.bleScannerEnabled = bleEnabled;
  s.rssi = rssi;
  return s;
}

// ============================================================================
// Original 10 Core Tests
// ============================================================================

void testPirWarmupSafety() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 60000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, -1, 85.0f, 1, 2400, true, -127));
    assert(d.state != RoomState::ABSENT);
    assert(!d.shouldTurnOffAc);
    assert(!d.shouldTurnOffLight);
    assert((d.activeRules & RULE_PIR_WARMUP) != 0);
  }
}

void testLeaveRoomForgotAcAndLightWithBle() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  // 0..120s: person awake inside with AC=ON, Light=ON, phone BLE near (-62 dBm)
  for (uint64_t t = 0; t <= 120000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 85.0f, 1, 2600, true, -62));
    assert(d.state == RoomState::AWAKE);
    assert(d.lightOn);
  }
  // At 125s: person walks through doorway (dist drops to 32 cm), trailing PIR=1
  RoomDecision dDoor = engine.update(makeSample(125000, 1, 32.0f, 1, 2600, true, -74));
  assert(dDoor.acOn);
  assert(dDoor.lightOn);

  // 130s..480s: door closes back to 85 cm, PIR=0, phone gone (-127), AC & Light left ON
  bool sawAbsent = false;
  bool sawAlert = false;
  bool sawAutoOff = false;
  bool verifiedOff = false;

  for (uint64_t t = 130000; t <= 480000; t += 5000) {
    int8_t vib = sawAutoOff ? 0 : 1;
    int16_t light = sawAutoOff ? 200 : 2600;
    RoomDecision d = engine.update(makeSample(t, 0, 85.0f, vib, light, true, -127));
    if (d.state == RoomState::ABSENT && d.confidence >= 0.75f) {
      sawAbsent = true;
    }
    if (d.shouldAlert) {
      sawAlert = true;
    }
    if (!sawAutoOff && (d.shouldTurnOffAc || d.shouldTurnOffLight)) {
      sawAutoOff = true;
      assert(d.shouldTurnOffAc);
      assert(d.shouldTurnOffLight);
      engine.notifyAutoOffTriggered(d.shouldTurnOffAc, d.shouldTurnOffLight, t);
    }
    if (d.verification == VerificationStatus::VERIFIED_OFF) {
      verifiedOff = true;
    }
  }

  assert(sawAbsent);
  assert(sawAlert);
  assert(sawAutoOff);
  assert(verifiedOff);
}

void testLeaveRoomWithoutBle() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  for (uint64_t t = 0; t <= 60000; t += 5000) {
    engine.update(makeSample(t, 1, 90.0f, 1, 2500, false));
  }
  // Exit via door at 65s
  engine.update(makeSample(65000, 1, 30.0f, 1, 2500, false));
  // One trailing PIR pulse at 70s inside grace period
  engine.update(makeSample(70000, 1, 90.0f, 1, 2500, false));

  bool triggeredAutoOff = false;
  for (uint64_t t = 75000; t <= 500000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 90.0f, 1, 2500, false));
    if (d.shouldTurnOffAc && d.shouldTurnOffLight) {
      triggeredAutoOff = true;
      assert(d.state == RoomState::ABSENT);
      assert(d.confidence >= 0.75f);
      break;
    }
  }
  assert(triggeredAutoOff);
}

void testSleepingWithAcNeverTurnsOff() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  // Settle baseline (3 samples) then enter through door and stay awake 1 min
  engine.update(makeSample(0, 1, 90.0f, 1, 2400, false));
  engine.update(makeSample(5000, 1, 90.0f, 1, 2400, false));
  engine.update(makeSample(10000, 1, 90.0f, 1, 2400, false));
  engine.update(makeSample(15000, 1, 35.0f, 1, 2400, false)); // entered door
  for (uint64_t t = 20000; t <= 60000; t += 5000) {
    engine.update(makeSample(t, 1, 90.0f, 1, 2400, false));
  }
  // Turns off light to sleep, stays inside for 30 minutes with PIR=0, AC=ON
  for (uint64_t t = 65000; t <= 1865000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 90.0f, 1, 150, false));
    assert(d.state != RoomState::ABSENT);
    assert(!d.shouldAlert);
    assert(!d.shouldTurnOffAc);
    assert(!d.shouldTurnOffLight);
    if (t >= 300000) {
      assert(d.state == RoomState::SLEEPING);
      assert(d.confidence >= 0.75f);
    }
  }
}

void testSittingStillWithLightAndBle() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  for (uint64_t t = 0; t <= 60000; t += 5000) {
    engine.update(makeSample(t, 1, 88.0f, 1, 2600, true, -60));
  }
  // Sits quietly studying for 12 minutes, light ON, BLE near, no door exit
  for (uint64_t t = 65000; t <= 780000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 88.0f, 1, 2600, true, -63));
    assert(d.state != RoomState::ABSENT);
    assert(!d.shouldTurnOffAc);
    assert(!d.shouldTurnOffLight);
    if (t >= 300000) {
      assert(d.state == RoomState::SLEEPING);
    }
  }
}

void testBriefDoorCheckReturnsToAwake() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 1, 2500, false));
  }
  // Door opens at 25s
  engine.update(makeSample(25000, 1, 28.0f, 1, 2500, false));
  // Person stays inside, moves again at 40s (after 10s doorExitGraceMs)
  engine.update(makeSample(30000, 0, 85.0f, 1, 2500, false));
  engine.update(makeSample(35000, 0, 85.0f, 1, 2500, false));
  RoomDecision dBack = engine.update(makeSample(40000, 1, 85.0f, 1, 2500, false));
  assert(dBack.state == RoomState::AWAKE);
  assert((dBack.activeRules & RULE_MOTION_AFTER_DOOR) != 0);
}

void testVibrationDebounceAndDoorAjar() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  // Initialize baseline at 85 cm
  engine.update(makeSample(0, 1, 85.0f, 0, 200));
  engine.update(makeSample(5000, 1, 85.0f, 0, 200));
  engine.update(makeSample(10000, 1, 85.0f, 0, 200));

  // Single stray vibration spike -> AC should stay OFF
  RoomDecision dSpike = engine.update(makeSample(15000, 1, 85.0f, 1, 200));
  assert(!dSpike.acOn);

  // Single stray upward ultrasonic reflection (220cm > 85cm) must NOT trigger door event in SHORTER_ONLY
  RoomDecision dEcho = engine.update(makeSample(20000, 1, 220.0f, 0, 200));
  assert((dEcho.activeRules & RULE_DOOR_EVENT_DETECTED) == 0);

  // Sustained door open blocking doorway beam (35cm < 85cm) for >30s -> doorOpenTooLong
  bool ajarFlagged = false;
  for (uint64_t t = 25000; t <= 65000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 35.0f, 0, 200));
    if (d.doorOpenTooLong) {
      ajarFlagged = true;
    }
  }
  assert(ajarFlagged);
}

void testBlockedBootDoorBaselineRecovery() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  // Person stands in doorway (35cm) during first 10s of boot, then steps away (90cm full door)
  engine.update(makeSample(0, 1, 35.0f, 0, 2200));
  engine.update(makeSample(5000, 1, 35.0f, 0, 2200));
  engine.update(makeSample(10000, 1, 90.0f, 0, 2200)); // median initially 35cm
  engine.update(makeSample(15000, 1, 90.0f, 0, 2200));
  engine.update(makeSample(20000, 1, 90.0f, 0, 2200));
  RoomDecision dRecovered = engine.update(makeSample(25000, 1, 90.0f, 0, 2200));
  assert(std::fabs(dRecovered.doorBaselineCm - 90.0f) < 1.0f);
  // Now walking past doorway (40cm) must trigger door event properly
  RoomDecision dWalk = engine.update(makeSample(30000, 1, 40.0f, 0, 2200));
  assert((dWalk.activeRules & RULE_DOOR_EVENT_DETECTED) != 0);
}

void testSensorFaultsGraceful() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  for (uint64_t t = 0; t <= 60000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, -1.0f, -1, -1, false, -127, NAN, NAN, -1.0f));
    assert(std::isfinite(d.confidence));
    assert(d.confidence >= 0.0f && d.confidence <= 0.99f);
    assert(d.state == RoomState::AWAKE);
  }
}

void testRetryCapWhenServoFails() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 1, 2600, true, -60));
  }
  engine.update(makeSample(25000, 1, 30.0f, 1, 2600, true, -75));

  int triggerCount = 0;
  bool reachedMaxRetries = false;
  for (uint64_t t = 30000; t <= 240000; t += 5000) {
    // Appliances stubbornly stay ON (e.g. servo misaligned)
    RoomDecision d = engine.update(makeSample(t, 0, 85.0f, 1, 2600, true, -127));
    if (d.shouldTurnOffAc || d.shouldTurnOffLight) {
      ++triggerCount;
      engine.notifyAutoOffTriggered(d.shouldTurnOffAc, d.shouldTurnOffLight, t);
    }
    if (d.verification == VerificationStatus::FAILED_MAX_RETRIES) {
      reachedMaxRetries = true;
    }
  }
  assert(triggerCount == 2); // maxAutoOffRetries == 2
  assert(reachedMaxRetries);
}

// ============================================================================
// Phase 1 Regression Tests (10 Edge-Case Tests)
// ============================================================================

void testFailedMaxRetriesResetsOnReturn() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 1, 2600, true, -60));
  }
  // Absence #1: Servo fails twice -> FAILED_MAX_RETRIES
  engine.update(makeSample(25000, 1, 30.0f, 1, 2600, true, -75));
  bool reachedFail = false;
  for (uint64_t t = 30000; t <= 240000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 85.0f, 1, 2600, true, -127));
    if (d.shouldTurnOffAc || d.shouldTurnOffLight) {
      engine.notifyAutoOffTriggered(d.shouldTurnOffAc, d.shouldTurnOffLight, t);
    }
    if (d.verification == VerificationStatus::FAILED_MAX_RETRIES) {
      reachedFail = true;
    }
  }
  assert(reachedFail);

  // Person returns home -> AWAKE must clear FAILED_MAX_RETRIES
  RoomDecision dReturn;
  for (uint64_t t = 245000; t <= 300000; t += 5000) {
    dReturn = engine.update(makeSample(t, 1, 85.0f, 1, 2600, true, -60));
  }
  assert(dReturn.state == RoomState::AWAKE);
  assert(dReturn.verification == VerificationStatus::NONE);

  // Absence #2: Next day leaves again -> Auto-off MUST trigger again
  engine.update(makeSample(305000, 1, 30.0f, 1, 2600, true, -75));
  bool autoOffNextDay = false;
  for (uint64_t t = 310000; t <= 450000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 85.0f, 1, 2600, true, -127));
    if (d.shouldTurnOffAc && d.shouldTurnOffLight) {
      autoOffNextDay = true;
      break;
    }
  }
  assert(autoOffNextDay);
}

void testDemoFastAcSpindownNoDoublePress() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 1, 2600, true, -60));
  }
  engine.update(makeSample(25000, 1, 30.0f, 1, 2600, true, -75));

  int acPressCount = 0;
  uint64_t firstPressMs = 0;
  bool verifiedOff = false;
  for (uint64_t t = 30000; t <= 180000; t += 5000) {
    int8_t vib = 1;
    int16_t light = 2600;
    if (acPressCount >= 1) {
      light = 200; // Light turns off immediately
      // AC fan spins down for ~6-10s (latched vib=1 for two 5s packets, then 0)
      vib = (t <= firstPressMs + 10000) ? 1 : 0;
    }
    RoomDecision d = engine.update(makeSample(t, 0, 85.0f, vib, light, true, -127));
    if (d.shouldTurnOffAc) {
      ++acPressCount;
      if (acPressCount == 1) {
        firstPressMs = t;
      }
      engine.notifyAutoOffTriggered(d.shouldTurnOffAc, d.shouldTurnOffLight, t);
    }
    if (d.verification == VerificationStatus::VERIFIED_OFF) {
      verifiedOff = true;
    }
  }
  // Must press ONLY once — a 2nd press would toggle the AC back ON!
  assert(acPressCount == 1);
  assert(verifiedOff);
}

void testFastExitMissedByUltrasonicStillAutoOffWithBle() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  for (uint64_t t = 0; t <= 15000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 1, 2600, true, -60));
  }
  // Entered earlier (sets hasDoorEvent_=true, motionConfirmedAfterDoor_=true)
  engine.update(makeSample(20000, 1, 30.0f, 1, 2600, true, -60));
  for (uint64_t t = 25000; t <= 120000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 1, 2600, true, -60));
  }

  // Walks out fast -> HC-SR04 misses crossing (stays 85cm), phone BLE departs (-127),
  // Light OFF + AC forgotten ON!
  bool sawAlert = false;
  bool sawAutoOffAc = false;
  for (uint64_t t = 125000; t <= 720000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 85.0f, 1, 150, true, -127));
    if (d.shouldAlert) {
      sawAlert = true;
    }
    if (d.shouldTurnOffAc) {
      sawAutoOffAc = true;
      assert(d.state == RoomState::ABSENT);
      assert(d.confidence >= 0.75f);
      break;
    }
  }
  assert(sawAlert);
  assert(sawAutoOffAc);
}

void testSleepingWithPhoneBtOffNeverTurnsOff() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  // BLE scanner is enabled, but user's phone BT is OFF since boot (never seen near).
  for (uint64_t t = 0; t <= 15000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 1, 2400, true, -127));
  }
  engine.update(makeSample(20000, 1, 30.0f, 1, 2400, true, -127)); // entered
  for (uint64_t t = 25000; t <= 90000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 1, 2400, true, -127));
  }
  // Turns off light and sleeps for 30 minutes with AC ON
  for (uint64_t t = 95000; t <= 1895000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 85.0f, 1, 150, true, -127));
    assert(d.state != RoomState::ABSENT);
    assert(!d.shouldTurnOffAc);
  }
}

void testBootedInsideWithBtOffNeverAutoOff() {
  // User is already in room at boot (NO door crossing since boot) and phone BT is OFF (NEVER_SEEN).
  // Neither sleeping in the dark nor studying still with light ON should falsely trigger ABSENT.
  {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    for (uint64_t t = 0; t <= 30000; t += 5000) {
      engine.update(makeSample(t, 1, 85.0f, 1, 2400, true, -127));
    }
    for (uint64_t t = 35000; t <= 1800000; t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 0, 85.0f, 1, 150, true, -127));
      assert(d.state != RoomState::ABSENT);
      assert(!d.shouldTurnOffAc);
    }
  }
  {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    for (uint64_t t = 0; t <= 30000; t += 5000) {
      engine.update(makeSample(t, 1, 85.0f, 1, 2600, true, -127));
    }
    for (uint64_t t = 35000; t <= 1800000; t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 0, 85.0f, 1, 2600, true, -127));
      assert(d.state != RoomState::ABSENT);
      assert(!d.shouldTurnOffAc);
      assert(!d.shouldTurnOffLight);
    }
  }
}

void testPuttingOnShoesAtOpenDoorThenLeaving() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 1, 2600, false));
  }
  // Opens door at 25s and stays in doorway putting on shoes for 20s (> doorExitGraceMs=15s)
  for (uint64_t t = 25000; t <= 45000; t += 5000) {
    engine.update(makeSample(t, 1, 35.0f, 1, 2600, false));
  }
  // Walks out and closes door at 50s, forgetting AC & Light ON (even without BLE)
  bool triggeredAutoOff = false;
  for (uint64_t t = 50000; t <= 600000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 85.0f, 1, 2600, false));
    if (d.shouldTurnOffAc && d.shouldTurnOffLight) {
      triggeredAutoOff = true;
      assert(d.state == RoomState::ABSENT);
      assert(d.confidence >= 0.75f);
      break;
    }
  }
  assert(triggeredAutoOff);
}

void testDoorProppedOpenPersonLeavesWithBle() {
  // Covers TC-E02: Door propped open continuously; person leaves through open door with phone.
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 15000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 1, 2600, true, -60));
  }
  // Door propped open (35cm) past doorAjarTimeoutMs (30s) while person is inside moving
  for (uint64_t t = 20000; t <= 60000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 35.0f, 1, 2600, true, -60));
    assert(d.state == RoomState::AWAKE);
  }
  // Person leaves through already-open door (dist stays 35cm, PIR=0, BLE departs)
  bool sawAutoOff = false;
  for (uint64_t t = 65000; t <= 240000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 35.0f, 1, 2600, true, -127));
    assert(d.doorOpenTooLong);
    if (d.shouldTurnOffAc && d.shouldTurnOffLight) {
      sawAutoOff = true;
      break;
    }
  }
  assert(sawAutoOff);
}

void testHighUltrasonicReflectionsDoNotCorruptBaseline() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 15000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 0, 200, false));
  }
  // 3 consecutive high readings (200cm > doorMaxAutoBaselineCm=160cm)
  for (uint64_t t = 20000; t <= 30000; t += 5000) {
    engine.update(makeSample(t, 1, 200.0f, 0, 200, false));
  }
  // Returning to normal 85cm must NOT look like doorOpenTooLong!
  for (uint64_t t = 35000; t <= 155000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 85.0f, 0, 200, false));
    assert(std::fabs(d.doorBaselineCm - 85.0f) < 1.0f);
    assert(!d.doorOpenTooLong);
  }
}

void testRemoteDashboardOffAndDarkExitRuleAndTempTrend() {
  RuleAIConfig cfg = RuleAIConfig::demoFast();
  cfg.lightInverted = true; // Verify active-low KY-018 mode (bright -> low ADC)
  AirtomicRuleEngine engine(cfg);

  // Bright light on KY-018 = low ADC (400), AC ON, temp starts at 28.0°C
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 85.0f, 1, 400, false, -127, 28.0f));
    assert(d.lightOn);
  }
  // After 30s (tempTrendWindowMs in demoFast), temp drops by 0.8°C -> RULE_TEMP_AC_COOLING
  RoomDecision dCool = engine.update(makeSample(30000, 1, 85.0f, 1, 400, false, -127, 27.2f));
  assert((dCool.activeRules & RULE_TEMP_AC_COOLING) != 0);

  // Person exits door at 35s
  engine.update(makeSample(35000, 1, 30.0f, 1, 400, false, -127, 27.2f));
  // Remote Dashboard turns off the light at 40s (dark on KY-018 -> high ADC 3800)
  engine.notifyRemoteOffTriggered(false, true, 40000);
  RoomDecision dRemote = engine.update(makeSample(40000, 0, 85.0f, 1, 3800, false, -127, 27.2f));
  assert(!dRemote.lightOn);
  assert((dRemote.activeRules & RULE_LIGHT_HUMAN_TOGGLED) == 0);
  assert(dRemote.verification == VerificationStatus::NONE);

  // Room is now dark with AC still ON after door exit -> RULE_DARK_ABSENT_AFTER_DOOR + auto-off AC
  bool sawDarkAbsentRule = false;
  bool autoOffAcOnly = false;
  for (uint64_t t = 45000; t <= 180000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 85.0f, 1, 3800, false, -127, 27.2f));
    if ((d.activeRules & RULE_DARK_ABSENT_AFTER_DOOR) != 0) {
      sawDarkAbsentRule = true;
    }
    if (d.shouldTurnOffAc) {
      autoOffAcOnly = true;
      assert(!d.shouldTurnOffLight);
      break;
    }
  }
  assert(sawDarkAbsentRule);
  assert(autoOffAcOnly);
}

void testHumanTurnsLightBackOnRightAfterAutoOff() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    engine.update(makeSample(t, 1, 85.0f, 0, 2600, false));
  }
  engine.update(makeSample(25000, 1, 30.0f, 0, 2600, false));

  bool triggeredOff = false;
  uint64_t offAtMs = 0;
  for (uint64_t t = 30000; t <= 180000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 85.0f, 0, 2600, false));
    if (d.shouldTurnOffLight) {
      triggeredOff = true;
      offAtMs = t;
      engine.notifyAutoOffTriggered(false, true, t);
      break;
    }
  }
  assert(triggeredOff);

  // Light turns OFF -> suppressed (not human toggle)
  RoomDecision dOff = engine.update(makeSample(offAtMs + 5000, 0, 85.0f, 0, 200, false));
  assert(!dOff.lightOn);
  assert((dOff.activeRules & RULE_LIGHT_HUMAN_TOGGLED) == 0);

  // Human returns 10s later and switches light back ON -> must register RULE_LIGHT_HUMAN_TOGGLED
  RoomDecision dBackOn = engine.update(makeSample(offAtMs + 10000, 1, 85.0f, 0, 2600, false));
  assert(dBackOn.lightOn);
  assert((dBackOn.activeRules & RULE_LIGHT_HUMAN_TOGGLED) != 0);
  assert(dBackOn.state == RoomState::AWAKE);
}

} // namespace

int main() {
  // Original 10 core tests
  testPirWarmupSafety();
  testLeaveRoomForgotAcAndLightWithBle();
  testLeaveRoomWithoutBle();
  testSleepingWithAcNeverTurnsOff();
  testSittingStillWithLightAndBle();
  testBriefDoorCheckReturnsToAwake();
  testVibrationDebounceAndDoorAjar();
  testBlockedBootDoorBaselineRecovery();
  testSensorFaultsGraceful();
  testRetryCapWhenServoFails();

  // Phase 1 regression tests
  testFailedMaxRetriesResetsOnReturn();
  testDemoFastAcSpindownNoDoublePress();
  testFastExitMissedByUltrasonicStillAutoOffWithBle();
  testSleepingWithPhoneBtOffNeverTurnsOff();
  testBootedInsideWithBtOffNeverAutoOff();
  testPuttingOnShoesAtOpenDoorThenLeaving();
  testDoorProppedOpenPersonLeavesWithBle();
  testHighUltrasonicReflectionsDoNotCorruptBaseline();
  testRemoteDashboardOffAndDarkExitRuleAndTempTrend();
  testHumanTurnsLightBackOnRightAfterAutoOff();

  std::cout << "All 20 C++ AirtomicRuleAI tests passed!\n";
  return 0;
}
