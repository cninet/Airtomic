#define AIRTOMIC_ML_INCLUDE_PARITY
#include "AirtomicRuleAI.h"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace airtomic_ai;

namespace {

// Helper with realistic room defaults (AC ON at vent: 15°C, 82%RH, vib=0 since SW-420 doesn't trigger)
SensorInput makeSample(uint64_t tMs, int8_t pir, float distCm, float tempC, float humPct,
                       int16_t lightRaw, int8_t vib = 0, float lux = -1.0f) {
  SensorInput s;
  s.timestampMs = tMs;
  s.tempC = tempC;
  s.humPct = humPct;
  s.vib = vib;
  s.distCm = distCm;
  s.pir = pir;
  s.lightRaw = lightRaw;
  s.lux = lux;
  s.bleScannerEnabled = false;
  s.rssi = -127;
  return s;
}

// ============================================================================
// 1. Pure ML Header Numerical Parity with Python scikit-learn (Auto-Synced)
// ============================================================================
void testMlHeaderNumericalParity() {
  using namespace airtomic_ml;
  assert(parity::kStatusCount > 0);
  for (int i = 0; i < parity::kStatusCount; ++i) {
    float p[kStatusNumClasses] = {};
    predictRoomStateProba(parity::kStatusIn[i], p);
    const float sum = p[0] + p[1] + p[2];
    assert(std::fabs(sum - 1.0f) < 1e-4f);
    for (int c = 0; c < kStatusNumClasses; ++c) {
      assert(std::fabs(p[c] - parity::kStatusProba[i][c]) < 5e-5f);
    }
    float conf = 0.0f;
    assert(predictRoomState(parity::kStatusIn[i], &conf) == parity::kStatusClass[i]);
    assert(std::fabs(conf - parity::kStatusProba[i][parity::kStatusClass[i]]) < 5e-5f);
  }

  if (kHasTrainedAcModel) {
    assert(parity::kAcCount > 0);
    for (int i = 0; i < parity::kAcCount; ++i) {
      const float pOn = predictAcOnProba(parity::kAcIn[i]);
      assert(std::fabs(pOn - parity::kAcProba[i]) < 5e-5f);
    }
  }
}

// ============================================================================
// 2. Hardware Warm-up Safety Guard (TC-E07)
// ============================================================================
void testPirWarmupSafety() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 60000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, -1, 105.0f, 15.0f, 82.0f, 2050));
    assert(d.state == RoomState::AWAKE);
    assert(!d.shouldTurnOffAc);
    assert(!d.shouldTurnOffLight);
    assert((d.activeRules & RULE_PIR_WARMUP) != 0);
  }
}

// ============================================================================
// 3. Leave Room Forgetting AC & Light (vib=0 -> Model 2 detects AC via DHT11!)
// ============================================================================
void testLeaveRoomForgotAcAndLight() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  // 0..120s: person awake inside with AC=ON (15°C, 82%RH, vib=0), Light=ON (2050)
  for (uint64_t t = 0; t <= 120000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2050, 0));
    assert(d.state == RoomState::AWAKE);
    assert(d.acOn);
    assert(d.lightOn);
  }

  // At 125s: walks out doorway (dist=30cm), trailing PIR=1 at 130s (within 15s grace)
  engine.update(makeSample(125000, 1, 30.0f, 15.0f, 82.0f, 2050, 0));
  engine.update(makeSample(130000, 1, 105.0f, 15.0f, 82.0f, 2050, 0));

  bool sawAbsent = false;
  bool sawAlert = false;
  bool sawAutoOff = false;
  uint64_t offAtMs = 0;
  bool verifiedOff = false;

  for (uint64_t t = 135000; t <= 600000; t += 5000) {
    float temp = 15.0f;
    float hum = 82.0f;
    int16_t ldr = 2050;
    if (sawAutoOff) {
      // Simulate AC warming up after Servo turns it off & Light turning dark immediately
      const float secSinceOff = static_cast<float>(t - offAtMs) / 1000.0f;
      temp = std::min(30.0f, 15.0f + secSinceOff * 0.20f);
      hum = std::max(45.0f, 82.0f - secSinceOff * 0.45f);
      ldr = 0;
    }

    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, temp, hum, ldr, 0));
    if (d.state == RoomState::ABSENT && d.confidence >= 0.75f) {
      sawAbsent = true;
    }
    if (d.shouldAlert) {
      sawAlert = true;
    }
    if (!sawAutoOff && (d.shouldTurnOffAc || d.shouldTurnOffLight)) {
      sawAutoOff = true;
      offAtMs = t;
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

// ============================================================================
// 4. Leave Room Dark With AC Forgotten ON (TC-E02: Status independent of Light!)
// ============================================================================
void testLeaveRoomForgotAcOnlyDarkRoom() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  for (uint64_t t = 0; t <= 60000; t += 5000) {
    engine.update(makeSample(t, 1, 105.0f, 14.5f, 83.0f, 2050, 0));
  }
  // Turns off light and exits through doorway at 65s
  engine.update(makeSample(65000, 1, 25.0f, 14.5f, 83.0f, 0, 0));

  bool autoOffAcOnly = false;
  for (uint64_t t = 70000; t <= 500000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, 14.5f, 83.0f, 0, 0));
    if (d.shouldTurnOffAc) {
      autoOffAcOnly = true;
      assert(d.state == RoomState::ABSENT);
      assert(!d.shouldTurnOffLight);
      assert(d.acOn && !d.lightOn);
      break;
    }
  }
  assert(autoOffAcOnly);
}

// ============================================================================
// 5. Sleeping With AC ON + Compressor Cycle + 2:21 AM 80.8cm Echo -> NEVER Auto-Off (TC-E01)
// ============================================================================
void testSleepingWithAcNeverTurnsOff() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  // Settle baseline at 105cm, enter through door, stay awake 1 min
  engine.update(makeSample(0, 1, 105.0f, 15.0f, 82.0f, 2050));
  engine.update(makeSample(5000, 1, 105.0f, 15.0f, 82.0f, 2050));
  engine.update(makeSample(10000, 1, 105.0f, 15.0f, 82.0f, 2050));
  engine.update(makeSample(15000, 1, 20.0f, 15.0f, 82.0f, 2050));  // entered door
  for (uint64_t t = 20000; t <= 60000; t += 5000) {
    engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2050));
  }

  // Sleeps in the dark for 30 min; includes a 24.2cm ultrasonic noise blip (80.8cm)
  // and a gradual AC night compressor cut (temp ramps 15.2°C -> 21.0°C over 5 min while hum rises to 90%)
  for (uint64_t t = 65000; t <= 1865000; t += 5000) {
    const float dist = (t == 600000) ? 80.83f : 105.2f;
    float temp = 15.2f;
    float hum = 83.0f;
    if (t >= 900000 && t <= 1200000) {
      const float frac = static_cast<float>(t - 900000) / 300000.0f;
      temp = 15.2f + frac * 5.8f;
      hum = 83.0f + frac * 7.0f;
    } else if (t > 1200000 && t <= 1350000) {
      const float frac = static_cast<float>(t - 1200000) / 150000.0f;
      temp = 21.0f - frac * 5.8f;
      hum = 90.0f - frac * 7.0f;
    }
    RoomDecision d = engine.update(makeSample(t, 0, dist, temp, hum, 0));
    assert(d.state != RoomState::ABSENT);
    assert(!d.shouldAlert);
    assert(!d.shouldTurnOffAc);
    assert(!d.shouldTurnOffLight);
    assert(d.acOn);
    if (t >= 480000) {
      assert(d.state == RoomState::SLEEPING);
      assert(d.confidence >= 0.75f);
    }
  }
}

// ============================================================================
// 6. Sitting Still Reading/Studying With Light ON -> NEVER Cuts Power
// ============================================================================
void testSittingStillWithLightOnNeverTurnsOff() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  for (uint64_t t = 0; t <= 60000; t += 5000) {
    engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2100));
  }
  for (uint64_t t = 65000; t <= 960000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, 15.0f, 82.0f, 2100));
    assert(d.state != RoomState::ABSENT);
    assert(!d.shouldTurnOffAc);
    assert(!d.shouldTurnOffLight);
    if (t >= 480000) {
      assert(d.state == RoomState::SLEEPING);
    }
  }
}

// ============================================================================
// 7. Booted Inside Room (No Door Event Since Boot) -> Never False ABSENT
// ============================================================================
void testBootedInsideWithoutDoorEventNeverAutoOff() {
  for (int16_t ldr : {0, 2100}) {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    for (uint64_t t = 0; t <= 30000; t += 5000) {
      engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, ldr));
    }
    for (uint64_t t = 35000; t <= 1800000; t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 0, 105.0f, 15.0f, 82.0f, ldr));
      assert(d.state != RoomState::ABSENT);
      assert(!d.shouldTurnOffAc);
      assert(!d.shouldTurnOffLight);
    }
  }
}

// ============================================================================
// 8. Putting on Shoes at Open Door (> 15s) Then Leaving -> Still Auto-Offs
// ============================================================================
void testPuttingOnShoesAtOpenDoorThenLeaving() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2050));
  }
  // Door stays open 20s (> doorExitGraceMs=15s) while person puts on shoes
  for (uint64_t t = 25000; t <= 45000; t += 5000) {
    engine.update(makeSample(t, 1, 35.0f, 15.0f, 82.0f, 2050));
  }
  // Closes door and leaves
  bool triggeredAutoOff = false;
  for (uint64_t t = 50000; t <= 600000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, 15.0f, 82.0f, 2050));
    if (d.shouldTurnOffAc && d.shouldTurnOffLight) {
      triggeredAutoOff = true;
      assert(d.state == RoomState::ABSENT);
      assert(d.confidence >= 0.75f);
      break;
    }
  }
  assert(triggeredAutoOff);
}

// ============================================================================
// 9. Brief Door Check Then Stays Inside -> Returns to AWAKE
// ============================================================================
void testBriefDoorCheckReturnsToAwake() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2050));
  }
  engine.update(makeSample(25000, 1, 28.0f, 15.0f, 82.0f, 2050));  // opens door
  engine.update(makeSample(30000, 0, 105.0f, 15.0f, 82.0f, 2050));
  engine.update(makeSample(35000, 0, 105.0f, 15.0f, 82.0f, 2050));
  // Moves again inside after 10s grace
  RoomDecision dBack = engine.update(makeSample(40000, 1, 105.0f, 15.0f, 82.0f, 2050));
  assert(dBack.state == RoomState::AWAKE);
  assert((dBack.activeRules & RULE_MOTION_AFTER_DOOR) != 0);
}

// ============================================================================
// 10. Model 2 (AC ML) Full Lifecycle: ON -> OFF -> ON (All With vib=0!)
// ============================================================================
void testModel2AcTransitionsAndHysteresis() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  uint64_t t = 0;

  // Phase 1: Boot with AC ON (14.5°C, 83%RH)
  for (int i = 0; i < 30; ++i, t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 14.5f, 83.0f, 2050, 0));
    assert(d.acOn);
  }

  // Phase 2: Turn AC OFF -> vent warms from 14.5°C to 29.5°C, hum drops 83% -> 42%
  bool turnedOff = false;
  for (int i = 1; i <= 40; ++i, t += 5000) {
    const float frac = static_cast<float>(i) / 40.0f;
    const float temp = 14.5f + frac * 15.0f;
    const float hum = 83.0f - frac * 41.0f;
    RoomDecision d = engine.update(makeSample(t, 1, 105.0f, temp, hum, 2050, 0));
    if (!d.acOn) {
      turnedOff = true;
    }
  }
  assert(turnedOff);

  // Steady AC OFF (30°C, 40%RH)
  for (int i = 0; i < 20; ++i, t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 30.0f, 40.0f, 2050, 0));
    assert(!d.acOn);
  }

  // Phase 3: Turn AC back ON -> vent cools from 30°C to 15°C, hum rises 40% -> 82%
  bool turnedBackOn = false;
  for (int i = 1; i <= 40; ++i, t += 5000) {
    const float frac = static_cast<float>(i) / 40.0f;
    const float temp = 30.0f - frac * 15.0f;
    const float hum = 40.0f + frac * 42.0f;
    RoomDecision d = engine.update(makeSample(t, 1, 105.0f, temp, hum, 2050, 0));
    if (d.acOn) {
      turnedBackOn = true;
    }
  }
  assert(turnedBackOn);
}

// ============================================================================
// 11. DHT11 Fault (NaN) -> Graceful Fallback to SW-420 Vibration Debounce (TC-F02)
// ============================================================================
void testDhtFaultFallbackToVibration() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  engine.update(makeSample(0, 1, 105.0f, NAN, NAN, 0, 0));
  engine.update(makeSample(5000, 1, 105.0f, NAN, NAN, 0, 0));
  // Single stray vibration spike -> AC stays OFF
  RoomDecision dSpike = engine.update(makeSample(10000, 1, 105.0f, NAN, NAN, 0, 1));
  assert(!dSpike.acOn);
  // Second hit inside window -> AC turns ON via fallback
  RoomDecision dOn = engine.update(makeSample(15000, 1, 105.0f, NAN, NAN, 0, 1));
  assert(dOn.acOn);
}

// ============================================================================
// 12. Ultrasonic Door Ajar & Stray Reflection Rejection (TC-E06)
// ============================================================================
void testUltrasonicDoorAjarAndEchoRejection() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  engine.update(makeSample(0, 1, 105.0f, 15.0f, 82.0f, 0));
  engine.update(makeSample(5000, 1, 105.0f, 15.0f, 82.0f, 0));
  engine.update(makeSample(10000, 1, 105.0f, 15.0f, 82.0f, 0));

  // Upward stray echo (220cm > 105cm) must NOT trigger door event
  RoomDecision dUp = engine.update(makeSample(15000, 1, 220.0f, 15.0f, 82.0f, 0));
  assert((dUp.activeRules & RULE_DOOR_EVENT_DETECTED) == 0);

  // Small 24cm noise dip (81cm, < 30cm threshold) must NOT trigger door event
  RoomDecision dNoise = engine.update(makeSample(20000, 1, 81.0f, 15.0f, 82.0f, 0));
  assert((dNoise.activeRules & RULE_DOOR_EVENT_DETECTED) == 0);

  // Sustained door open (35cm) past doorAjarTimeoutMs (30s in demoFast) -> doorOpenTooLong
  bool ajarFlagged = false;
  for (uint64_t t = 25000; t <= 65000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 35.0f, 15.0f, 82.0f, 0));
    if (d.doorOpenTooLong) {
      ajarFlagged = true;
    }
  }
  assert(ajarFlagged);
}

// ============================================================================
// 13. Blocked Boot Baseline Recovery & High-Reflection Protection
// ============================================================================
void testBlockedBootBaselineRecoveryAndHighReflection() {
  {
    AirtomicRuleEngine engine(RuleAIConfig::demoFast());
    engine.update(makeSample(0, 1, 35.0f, 25.0f, 50.0f, 2050));
    engine.update(makeSample(5000, 1, 35.0f, 25.0f, 50.0f, 2050));
    engine.update(makeSample(10000, 1, 105.0f, 25.0f, 50.0f, 2050));
    engine.update(makeSample(15000, 1, 105.0f, 25.0f, 50.0f, 2050));
    engine.update(makeSample(20000, 1, 105.0f, 25.0f, 50.0f, 2050));
    RoomDecision dRec = engine.update(makeSample(25000, 1, 105.0f, 25.0f, 50.0f, 2050));
    assert(std::fabs(dRec.doorBaselineCm - 105.0f) < 1.0f);
    RoomDecision dWalk = engine.update(makeSample(30000, 1, 40.0f, 25.0f, 50.0f, 2050));
    assert((dWalk.activeRules & RULE_DOOR_EVENT_DETECTED) != 0);
  }
  {
    AirtomicRuleEngine engine(RuleAIConfig::demoFast());
    for (uint64_t t = 0; t <= 15000; t += 5000) {
      engine.update(makeSample(t, 1, 105.0f, 25.0f, 50.0f, 0));
    }
    for (uint64_t t = 20000; t <= 30000; t += 5000) {
      engine.update(makeSample(t, 1, 200.0f, 25.0f, 50.0f, 0));
    }
    for (uint64_t t = 35000; t <= 155000; t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 25.0f, 50.0f, 0));
      assert(std::fabs(d.doorBaselineCm - 105.0f) < 1.0f);
      assert(!d.doorOpenTooLong);
    }
  }
}

// ============================================================================
// 14. All Sensors Faulty -> Graceful Finite Output
// ============================================================================
void testSensorFaultsGraceful() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  for (uint64_t t = 0; t <= 60000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, -1.0f, NAN, NAN, -1, -1, -1.0f));
    assert(std::isfinite(d.confidence));
    assert(d.confidence >= 0.0f && d.confidence <= 0.99f);
    assert(d.state == RoomState::AWAKE);
  }
}

// ============================================================================
// 15. Retry Cap When Servo Fails & Automatic Reset When Human Returns
// ============================================================================
void testRetryCapAndResetOnReturn() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2050));
  }
  // Absence #1: Servo fails twice (AC stays cold, light stays bright)
  engine.update(makeSample(25000, 1, 30.0f, 15.0f, 82.0f, 2050));
  int triggerCount = 0;
  bool reachedFail = false;
  for (uint64_t t = 30000; t <= 240000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, 15.0f, 82.0f, 2050));
    if (d.shouldTurnOffAc || d.shouldTurnOffLight) {
      ++triggerCount;
      engine.notifyAutoOffTriggered(d.shouldTurnOffAc, d.shouldTurnOffLight, t);
    }
    if (d.verification == VerificationStatus::FAILED_MAX_RETRIES) {
      reachedFail = true;
    }
  }
  assert(triggerCount == 2);
  assert(reachedFail);

  // Person returns -> AWAKE clears FAILED_MAX_RETRIES
  RoomDecision dRet;
  for (uint64_t t = 245000; t <= 300000; t += 5000) {
    dRet = engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2050));
  }
  assert(dRet.state == RoomState::AWAKE);
  assert(dRet.verification == VerificationStatus::NONE);

  // Absence #2: leaves again -> Auto-Off must fire normally
  engine.update(makeSample(305000, 1, 30.0f, 15.0f, 82.0f, 2050));
  bool autoOffNextDay = false;
  for (uint64_t t = 310000; t <= 450000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, 15.0f, 82.0f, 2050));
    if (d.shouldTurnOffAc && d.shouldTurnOffLight) {
      autoOffNextDay = true;
      break;
    }
  }
  assert(autoOffNextDay);
}

// ============================================================================
// 16. demoFast AC Warm-up Verification (Must Press Only ONCE, Never Toggle Back ON)
// ============================================================================
void testDemoFastAcWarmupNoDoublePress() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2050));
  }
  engine.update(makeSample(25000, 1, 30.0f, 15.0f, 82.0f, 2050));

  int acPressCount = 0;
  uint64_t firstPressMs = 0;
  bool verifiedOff = false;
  for (uint64_t t = 30000; t <= 180000; t += 5000) {
    float temp = 15.0f;
    float hum = 82.0f;
    int16_t ldr = 2050;
    if (acPressCount >= 1) {
      ldr = 0;
      const float dtSec = static_cast<float>(t - firstPressMs) / 1000.0f;
      // Realistic vent warmup (+3.5°C in 20s) -> Model 2 flips AC OFF before 25s verifyWaitMs
      temp = std::min(29.0f, 15.0f + dtSec * 0.25f);
      hum = std::max(45.0f, 82.0f - dtSec * 0.60f);
    }
    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, temp, hum, ldr));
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
  assert(acPressCount == 1);
  assert(verifiedOff);
}

// ============================================================================
// 17. Calibrated LDR Hysteresis (ON >= 1500, OFF <= 1000; 1231 dip stays ON) + Inverted KY-018 + Remote OFF
// ============================================================================
void testLdrHysteresisRemoteOffAndHumanReturn() {
  // Exact hysteresis boundaries (1500 ON / 1000 OFF) + real room LDR dip check (1231 stays ON)
  {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    RoomDecision dBelowOn = engine.update(makeSample(0, 1, 105.0f, 25.0f, 50.0f, 1499));
    assert(!dBelowOn.lightOn);
    RoomDecision dOnEdge = engine.update(makeSample(5000, 1, 105.0f, 25.0f, 50.0f, 1500));
    assert(dOnEdge.lightOn);
    RoomDecision dDip = engine.update(makeSample(10000, 1, 105.0f, 25.0f, 50.0f, 1231));
    assert(dDip.lightOn);
    RoomDecision dAboveOff = engine.update(makeSample(15000, 1, 105.0f, 25.0f, 50.0f, 1001));
    assert(dAboveOff.lightOn);
    RoomDecision dOffEdge = engine.update(makeSample(20000, 1, 105.0f, 25.0f, 50.0f, 1000));
    assert(!dOffEdge.lightOn);
    RoomDecision dDeadband = engine.update(makeSample(25000, 1, 105.0f, 25.0f, 50.0f, 1231));
    assert(!dDeadband.lightOn);
    RoomDecision dBright = engine.update(makeSample(30000, 1, 105.0f, 25.0f, 50.0f, 2050));
    assert(dBright.lightOn);
    RoomDecision dDark = engine.update(makeSample(35000, 1, 105.0f, 25.0f, 50.0f, 0));
    assert(!dDark.lightOn);
  }

  // Active-low KY-018 + Remote OFF suppression + Human toggling light back ON
  {
    RuleAIConfig cfg = RuleAIConfig::demoFast();
    cfg.lightInverted = true;
    AirtomicRuleEngine engine(cfg);
    for (uint64_t t = 0; t <= 20000; t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 400));
      assert(d.lightOn);
    }
    engine.notifyRemoteOffTriggered(false, true, 25000);
    RoomDecision dRem = engine.update(makeSample(25000, 0, 105.0f, 15.0f, 82.0f, 3900));
    assert(!dRem.lightOn);
    assert((dRem.activeRules & RULE_LIGHT_HUMAN_TOGGLED) == 0);

    // Human returns and switches light ON -> registers RULE_LIGHT_HUMAN_TOGGLED + AWAKE
    RoomDecision dBack = engine.update(makeSample(35000, 1, 105.0f, 15.0f, 82.0f, 400));
    assert(dBack.lightOn);
    assert((dBack.activeRules & RULE_LIGHT_HUMAN_TOGGLED) != 0);
    assert(dBack.state == RoomState::AWAKE);
  }
}

// ============================================================================
// 18. Transient DHT11 NaN Glitch Must Hold ML AC State (Never Flip OFF or False Verify)
// ============================================================================
void testDhtTransientNanGlitchHoldsAcState() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  // Establish AC=ON via Model 2 (15°C, 82%RH, vib=0)
  for (uint64_t t = 0; t <= 20000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2050, 0));
    assert(d.acOn);
  }
  // Exit door and arm Auto-Off -> verification enters PENDING
  engine.update(makeSample(25000, 1, 30.0f, 15.0f, 82.0f, 2050, 0));
  uint64_t triggeredAt = 0;
  for (uint64_t t = 30000; t <= 120000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, 15.0f, 82.0f, 2050, 0));
    if (d.shouldTurnOffAc) {
      triggeredAt = t;
      engine.notifyAutoOffTriggered(true, true, t);
      break;
    }
  }
  assert(triggeredAt > 0);

  // Simulate 2-packet DHT11 NaN read glitch while AC is still ON (vib=0) and light turned OFF
  for (uint64_t dt = 5000; dt <= 10000; dt += 5000) {
    RoomDecision dGlitch = engine.update(makeSample(triggeredAt + dt, 0, 105.0f, NAN, NAN, 0, 0));
    assert(dGlitch.acOn);
    assert(dGlitch.verification == VerificationStatus::PENDING);
  }
}

// ============================================================================
// 19. 2-Sample ABSENT Debounce Suppresses Single-Packet Door-Entry Pause
// ============================================================================
void testAbsentDebounceSuppressesSinglePacketDoorPause() {
  AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
  for (uint64_t t = 0; t <= 30000; t += 5000) {
    engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2050));
  }
  // Door opens at 35s, person pauses 1 packet (40s, pir=0), then moves inside at 45s (pir=1)
  engine.update(makeSample(35000, 1, 25.0f, 15.0f, 82.0f, 2050));
  RoomDecision dPause1 = engine.update(makeSample(40000, 0, 105.0f, 15.0f, 82.0f, 2050));
  assert(dPause1.state != RoomState::ABSENT);
  RoomDecision dMoved = engine.update(makeSample(45000, 1, 105.0f, 15.0f, 82.0f, 2050));
  assert(dMoved.state == RoomState::AWAKE);
}

// ============================================================================
// 20. Model 2 Physical Signs & Ambient-RH Generalization (Humid BKK OFF / Dry ON)
// ============================================================================
void testModel2HumidOffAndDryOnGeneralization() {
  // Temperature EMA & all temperature-delta weights must be strictly negative (colder -> AC ON);
  // 120s humidity delta weight must be non-negative (wet-coil/cooling RH rise -> AC ON).
  for (int i = 0; i < 5; ++i) {
    assert(airtomic_ml::kAcWeights[i] < 0.0f);
  }
  assert(airtomic_ml::kAcWeights[5] >= 0.0f);

  // Humid Bangkok AC-OFF rooms (must NEVER be misclassified as AC ON or trigger Auto-Off)
  const float humidOffCases[4][2] = {
      {30.0f, 65.0f},
      {28.0f, 75.0f},
      {27.0f, 80.0f},
      {33.0f, 70.0f},
  };
  for (const auto &c : humidOffCases) {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    for (uint64_t t = 0; t <= 120000; t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, c[0], c[1], 0, 0));
      assert(!d.acOn);
    }
    // Exit room -> must stay acOn=false and never press AC toggle button
    engine.update(makeSample(125000, 1, 30.0f, c[0], c[1], 0, 0));
    for (uint64_t t = 130000; t <= 420000; t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 0, 105.0f, c[0], c[1], 0, 0));
      assert(!d.acOn);
      assert(!d.shouldTurnOffAc);
    }
  }

  // Dry air-conditioned / demo rooms (must be classified as AC ON even at lower RH)
  const float dryOnCases[3][2] = {
      {20.0f, 55.0f},
      {22.0f, 50.0f},
      {18.0f, 60.0f},
  };
  for (const auto &c : dryOnCases) {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    for (uint64_t t = 0; t <= 120000; t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, c[0], c[1], 2050, 0));
      assert(d.acOn);
    }
  }
}

// ============================================================================
// 21. AC Consecutive-Sample Debounce Rejects Brief DHT Jitter & False Verify
// ============================================================================
void testAcDebounceRejectsBriefJitterAndFalseVerify() {
  // Part A: Steady AC ON (20.5°C) with 2-packet warm DHT11 spike (below 4-sample off debounce)
  // must stay acOn=true and must NOT prematurely mark PENDING verification as VERIFIED_OFF.
  {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    uint64_t t = 0;
    for (int i = 0; i < 30; ++i, t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 20.5f, 88.0f, 0, 0));
      assert(d.acOn);
    }
    engine.update(makeSample(t, 1, 30.0f, 20.5f, 88.0f, 0, 0));
    t += 5000;

    uint64_t triggeredAt = 0;
    for (; t <= 600000; t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 0, 105.0f, 20.5f, 88.0f, 0, 0));
      if (d.shouldTurnOffAc) {
        triggeredAt = t;
        engine.notifyAutoOffTriggered(true, false, t);
        t += 5000;
        break;
      }
    }
    assert(triggeredAt > 0);

    // 2 brief warm jitter packets (Model 2 p_on drops <= 0.40) then returns cold: must stay PENDING
    bool sawLowProba = false;
    for (int k = 0; k < 2; ++k, t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 0, 105.0f, 25.5f, 80.0f, 0, 0));
      if (engine.lastAcProbability() <= 0.40f) {
        sawLowProba = true;
      }
      assert(d.acOn);
      assert(d.verification == VerificationStatus::PENDING);
    }
    assert(sawLowProba);

    RoomDecision dBack = engine.update(makeSample(t, 0, 105.0f, 19.0f, 88.0f, 0, 0));
    assert(dBack.acOn);
    assert(dBack.verification == VerificationStatus::PENDING);
  }

  // Part B: Steady AC OFF (29°C) with 1-packet cool glitch (-2.5°C -> p_on > 0.75) stays OFF
  {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    uint64_t t = 0;
    for (int i = 0; i < 30; ++i, t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 29.0f, 55.0f, 0, 0));
      assert(!d.acOn);
    }
    RoomDecision dGlitch = engine.update(makeSample(t, 1, 105.0f, 26.5f, 55.0f, 0, 0));
    t += 5000;
    assert(engine.lastAcProbability() >= 0.60f);
    assert(!dGlitch.acOn);

    for (int k = 0; k < 3; ++k, t += 5000) {
      RoomDecision dBack = engine.update(makeSample(t, 1, 105.0f, 29.0f, 55.0f, 0, 0));
      assert(!dBack.acOn);
    }
    assert(engine.lastAcProbability() < 0.60f);
  }
}

// ============================================================================
// 22. Per-Target VERIFIED_OFF Latch Prevents Double-Press Toggle Back ON
// ============================================================================
void testVerifiedOffLocksTargetAgainstDoublePress() {
  AirtomicRuleEngine engine(RuleAIConfig::demoFast());
  uint64_t t = 0;
  for (int i = 0; i < 6; ++i, t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2050, 0));
    assert(d.acOn && d.lightOn);
  }

  // Exit room with AC + Light ON
  engine.update(makeSample(t, 1, 30.0f, 15.0f, 82.0f, 2050, 0));
  t += 5000;

  // Attempt #1: simulate only AC servo triggered (Light servo busy/deferred)
  int acTriggers = 0;
  int lightTriggers = 0;
  uint64_t acOffAt = 0;
  for (; t <= 120000; t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, 15.0f, 82.0f, 2050, 0));
    if (d.shouldTurnOffAc) {
      ++acTriggers;
      acOffAt = t;
      assert(d.shouldTurnOffLight);
      engine.notifyAutoOffTriggered(true, false, t);
      t += 5000;
      break;
    }
  }
  assert(acTriggers == 1);

  // AC warms up -> becomes VERIFIED_OFF (Light still ON, not yet triggered)
  bool acVerified = false;
  for (int i = 0; i < 8; ++i, t += 5000) {
    const float dtSec = static_cast<float>(t - acOffAt) / 1000.0f;
    const float temp = std::min(29.0f, 15.0f + dtSec * 0.25f);
    const float hum = std::max(45.0f, 82.0f - dtSec * 0.60f);
    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, temp, hum, 2050, 0));
    if (d.verification == VerificationStatus::VERIFIED_OFF) {
      acVerified = true;
    }
    if (d.shouldTurnOffLight && lightTriggers == 0) {
      ++lightTriggers;
      assert(!d.shouldTurnOffAc);
      engine.notifyAutoOffTriggered(false, true, t);
    }
  }
  assert(acVerified);
  // Light (which was NOT yet verified off) must still be triggered after cooldown
  assert(lightTriggers == 1);

  // Light turns OFF -> verified; now inject a sustained cold bounce past cooldown (acOn becomes true)
  bool sawAcBounceOn = false;
  for (int i = 0; i < 20; ++i, t += 5000) {
    const float temp = (i >= 2) ? 14.0f : 29.0f;
    const float hum = (i >= 2) ? 85.0f : 45.0f;
    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, temp, hum, 0, 0));
    if (d.acOn) {
      sawAcBounceOn = true;
    }
    // Critical safety invariant: AC was already VERIFIED_OFF in this absence -> NEVER press again!
    assert(!d.shouldTurnOffAc);
    assert(!d.shouldTurnOffLight);
  }
  assert(sawAcBounceOn);
  assert(acTriggers == 1);

  // Human returns (AWAKE) -> clears per-target verified-off latches
  for (int i = 0; i < 6; ++i, t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 2050, 0));
    assert(d.state == RoomState::AWAKE);
    assert(d.verification == VerificationStatus::NONE);
  }

  // Next absence -> AC Auto-Off must fire normally again
  engine.update(makeSample(t, 1, 30.0f, 15.0f, 82.0f, 2050, 0));
  t += 5000;
  bool firedAgainNextAbsence = false;
  for (int i = 0; i < 25; ++i, t += 5000) {
    RoomDecision d = engine.update(makeSample(t, 0, 105.0f, 15.0f, 82.0f, 2050, 0));
    if (d.shouldTurnOffAc && d.shouldTurnOffLight) {
      firedAgainNextAbsence = true;
      break;
    }
  }
  assert(firedAgainNextAbsence);
}

// ============================================================================
// 23. Permanent DHT11 Outage Falls Back Safely (Never Latches acOn=true Forever)
// ============================================================================
void testDhtPermanentFaultFallsBackAndRecovers() {
  // Part A: AC=ON via ML (15°C, 82%RH, vib=0), then DHT11 dies permanently.
  // Must hold acOn=true while < dhtNanHoldTimeoutMs (30s in roomDefault), then fall back to SW-420
  // (vib=0 -> acOn=false) so Auto-Off never triggers blind AC retries.
  {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    uint64_t t = 0;
    for (int i = 0; i < 10; ++i, t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 0, 0));
      assert(d.acOn);
    }
    const uint64_t lastValidMs = t - 5000;

    // 5 NaN packets (5s..25s < 30s hold): holds last ML AC state
    for (int k = 1; k <= 5; ++k, t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, NAN, NAN, 0, 0));
      assert(t - lastValidMs < engine.config().dhtNanHoldTimeoutMs);
      assert(d.acOn);
    }

    // At +30s (>= dhtNanHoldTimeoutMs): exits hold -> falls back to SW-420 (vib=0 -> acOn=false)
    RoomDecision dFallback = engine.update(makeSample(t, 1, 105.0f, NAN, NAN, 0, 0));
    t += 5000;
    assert(!dFallback.acOn);

    // Exiting room while DHT11 remains dead must NOT fire blind AC Auto-Off presses
    engine.update(makeSample(t, 1, 30.0f, NAN, NAN, 0, 0));
    t += 5000;
    for (int i = 0; i < 60; ++i, t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 0, 105.0f, NAN, NAN, 0, 0));
      assert(!d.acOn);
      assert(!d.shouldTurnOffAc);
    }

    // DHT11 later recovers at warm 29°C: fresh re-init classifies OFF cleanly without stale deltas
    RoomDecision dRecOff = engine.update(makeSample(t, 1, 105.0f, 29.0f, 55.0f, 0, 0));
    assert(!dRecOff.acOn);
  }

  // Part B: DHT11 dies permanently while SW-420 IS vibrating (vib=1) -> seamlessly keeps AC ON,
  // then turns OFF once vibration stops past acVibOffGraceMs.
  {
    AirtomicRuleEngine engine(RuleAIConfig::demoFast());
    uint64_t t = 0;
    for (int i = 0; i < 6; ++i, t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 0, 1));
      assert(d.acOn);
    }
    // Prolonged DHT NaN with vib=1: stays ON past 15s hold timeout
    for (int i = 0; i < 6; ++i, t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, NAN, NAN, 0, 1));
      assert(d.acOn);
    }
    // Vibration stops -> turns OFF after acVibOffGraceMs (8s in demoFast)
    engine.update(makeSample(t, 1, 105.0f, NAN, NAN, 0, 0));
    t += 5000;
    RoomDecision dOff = engine.update(makeSample(t, 1, 105.0f, NAN, NAN, 0, 0));
    assert(!dOff.acOn);
  }

  // Part C: DHT11 dies permanently AND SW-420 is invalid (vib=-1) -> fail-safe acOn=false
  {
    AirtomicRuleEngine engine(RuleAIConfig::demoFast());
    uint64_t t = 0;
    for (int i = 0; i < 6; ++i, t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 0, -1));
      assert(d.acOn);
    }
    // 5s & 10s hold (< 15s), then 15s timeout clears acOn safely
    assert(engine.update(makeSample(t, 1, 105.0f, NAN, NAN, 0, -1)).acOn);
    t += 5000;
    assert(engine.update(makeSample(t, 1, 105.0f, NAN, NAN, 0, -1)).acOn);
    t += 5000;
    RoomDecision dFailSafe = engine.update(makeSample(t, 1, 105.0f, NAN, NAN, 0, -1));
    assert(!dFailSafe.acOn);
  }
}

// ============================================================================
// 24. Packet Gap (> sensorGapResetMs) Resets AC, PIR & Vib Ring Buffers Cleanly
// ============================================================================
void testPacketGapResetsAcAndPirRingBuffers() {
  // Part A: AC gap reset prevents bogus cross-gap deltas & stale EMA lag
  {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    uint64_t t = 0;
    // Steady cold AC ON (15°C, 82%RH) for 2 minutes (fills full 120s AC ring buffer)
    for (int i = 0; i < 25; ++i, t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 0, 0));
      assert(d.acOn);
    }
    // Simulate 5-minute Sensor Node disconnect (300s gap >= sensorGapResetMs=30s).
    // On reconnect, AC is still ON at 21.0°C (compressor cycled higher).
    // Without gap reset, temp_ema_d15s..d120s would see a huge +6°C warming jump and falsely drop P(ON).
    t += 300000;
    RoomDecision dStillOn = engine.update(makeSample(t, 1, 105.0f, 21.0f, 75.0f, 0, 0));
    assert(dStillOn.acOn);
    assert(engine.lastAcProbability() >= 0.85f);

    // Another 5-minute gap, during which AC was turned OFF (now 29.5°C, 55%RH).
    // Gap reset lets Model 2 classify OFF immediately without waiting for stale 21°C EMA to decay.
    t += 300000;
    RoomDecision dNowOff = engine.update(makeSample(t, 1, 105.0f, 29.5f, 55.0f, 0, 0));
    assert(!dNowOff.acOn);
    assert(engine.lastAcProbability() <= 0.15f);
  }

  // Part B: PIR gap reset clears stale motion history from before a long outage
  {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    uint64_t t = 0;
    // Active motion for 2.5 minutes (fills PIR ring with 1s -> pir_rate_short/mid/long = 1.0)
    for (int i = 0; i < 30; ++i, t += 5000) {
      RoomDecision d = engine.update(makeSample(t, 1, 105.0f, 15.0f, 82.0f, 0, 0));
      assert(d.state == RoomState::AWAKE);
    }
    // 10-minute packet outage while person falls asleep inside (no door event)
    t += 600000;
    RoomDecision dAfterGap = engine.update(makeSample(t, 0, 105.0f, 15.0f, 82.0f, 0, 0));
    // Stale PIR ring must be cleared so pir_rate_* = 0.0 -> immediately SLEEPING (not AWAKE)
    assert(dAfterGap.state == RoomState::SLEEPING);
  }

  // Part C: SW-420 fallback vib ring resets across long gap (single stray spikes don't combine)
  {
    AirtomicRuleEngine engine(RuleAIConfig::roomDefault());
    RoomDecision d1 = engine.update(makeSample(0, 1, 105.0f, NAN, NAN, 0, 1));
    assert(!d1.acOn);
    // 5 minutes later, another single stray vib=1 must NOT combine with the 5-min-old hit
    RoomDecision d2 = engine.update(makeSample(300000, 1, 105.0f, NAN, NAN, 0, 1));
    assert(!d2.acOn);
  }
}

} // namespace

int main() {
  testMlHeaderNumericalParity();
  testPirWarmupSafety();
  testLeaveRoomForgotAcAndLight();
  testLeaveRoomForgotAcOnlyDarkRoom();
  testSleepingWithAcNeverTurnsOff();
  testSittingStillWithLightOnNeverTurnsOff();
  testBootedInsideWithoutDoorEventNeverAutoOff();
  testPuttingOnShoesAtOpenDoorThenLeaving();
  testBriefDoorCheckReturnsToAwake();
  testModel2AcTransitionsAndHysteresis();
  testDhtFaultFallbackToVibration();
  testUltrasonicDoorAjarAndEchoRejection();
  testBlockedBootBaselineRecoveryAndHighReflection();
  testSensorFaultsGraceful();
  testRetryCapAndResetOnReturn();
  testDemoFastAcWarmupNoDoublePress();
  testLdrHysteresisRemoteOffAndHumanReturn();
  testDhtTransientNanGlitchHoldsAcState();
  testAbsentDebounceSuppressesSinglePacketDoorPause();
  testModel2HumidOffAndDryOnGeneralization();
  testAcDebounceRejectsBriefJitterAndFalseVerify();
  testVerifiedOffLocksTargetAgainstDoublePress();
  testDhtPermanentFaultFallsBackAndRecovers();
  testPacketGapResetsAcAndPirRingBuffers();

  std::cout << "All 24 C++ Airtomic On-Device ML tests passed!\n";
  return 0;
}
