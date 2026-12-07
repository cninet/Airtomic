#pragma once

#include <cmath>
#include <cstdint>

#include "AirtomicMLModel.h"

namespace airtomic_ai {

enum class RoomState : uint8_t {
  AWAKE = 0,
  SLEEPING = 1,
  ABSENT = 2,
};

enum class DoorTriggerMode : uint8_t {
  // Mounted on wall beside doorway: full doorway = baseline; door open or person walking makes dist shorter.
  SHORTER_ONLY = 0,
  // Mounted facing door leaf where opening can make dist either shorter or longer.
  BOTH_DIRECTIONS = 1,
};

enum class VerificationStatus : uint8_t {
  NONE = 0,
  PENDING = 1,
  VERIFIED_OFF = 2,
  RETRY_NEEDED = 3,
  FAILED_MAX_RETRIES = 4,
};

// Purely informational diagnostic flags for Serial/test observability (NOT used for ML classification).
enum RuleFlag : uint32_t {
  RULE_NONE = 0,
  RULE_PIR_WARMUP = 1u << 0,
  RULE_PIR_ACTIVE = 1u << 1,
  RULE_PIR_RECENT_STILL = 1u << 2,
  RULE_PIR_PROLONGED_STILL = 1u << 3,
  RULE_DOOR_EVENT_DETECTED = 1u << 4,
  RULE_DOOR_EXIT_UNCONFIRMED = 1u << 5,
  RULE_MOTION_AFTER_DOOR = 1u << 6,
  RULE_NO_DOOR_LONG_IDLE = 1u << 7,
  RULE_DOOR_OPEN_TOO_LONG = 1u << 8,
  RULE_BLE_NEAR = 1u << 9,
  RULE_BLE_FAR_OR_LOST = 1u << 10,
  RULE_LIGHT_DARK_INSIDE = 1u << 11,
  RULE_LIGHT_ON_WHILE_IDLE = 1u << 12,
  RULE_LIGHT_HUMAN_TOGGLED = 1u << 13,
  RULE_TEMP_AC_COOLING = 1u << 14,
  RULE_DARK_ABSENT_AFTER_DOOR = 1u << 15,
};

struct SensorInput {
  uint64_t timestampMs = 0;       // Monotonic ms (e.g. esp_timer_get_time() / 1000ULL)
  float tempC = NAN;              // DHT11/DHT22 °C, NAN if invalid
  float humPct = NAN;             // DHT11/DHT22 %RH, NAN if invalid
  int8_t vib = -1;                // SW-420/KY-002: 1=vibration, 0=none, -1=invalid (fallback only)
  float distCm = -1.0f;           // HC-SR04 distance in cm, <0 if no echo/invalid
  int8_t pir = -1;                // HC-SR501: -1=warmup/invalid, 0=idle, 1=motion
  int16_t lightRaw = -1;          // LDR ADC 0..4095, -1 if unavailable
  float lux = -1.0f;              // BH1750 lux >= 0, <0 if unavailable
  bool bleScannerEnabled = false; // Deprecated (kept for API compatibility; BLE disabled)
  int16_t rssi = -127;            // Deprecated (kept for API compatibility)
};

struct RuleAIConfig {
  // Light detection (calibrated hysteresis from real room LDR data: OFF=0, ON=1231..2425)
  // NOTE: Set true if using an active-low LDR module such as KY-018 (bright -> low ADC).
  bool lightInverted = false;
  int16_t lightRawOnThreshold = 1500;
  int16_t lightRawOffThreshold = 1000;
  float luxOnThreshold = 60.0f;
  float luxOffThreshold = 35.0f;

  // AC detection: Model 2 (DHT11 Logistic Regression) with probability hysteresis +
  // consecutive-sample debounce; falls back to SW-420 vibration debounce only if DHT11 is NaN.
  bool useMlAcModel = airtomic_ml::kHasTrainedAcModel;
  float acProbaOnThreshold = 0.60f;
  float acProbaOffThreshold = 0.40f;
  uint8_t acOnDebounceSamples = 3;     // Require 3 consecutive ticks >= onThreshold (~15s)
  uint8_t acOffDebounceSamples = 4;    // Require 4 consecutive ticks <= offThreshold (~20s)
  uint32_t dhtNanHoldTimeoutMs = 30000; // Hold last ML AC state on transient NaN, then fallback
  uint32_t sensorGapResetMs = 30000;    // Reset sample-indexed ring buffers/EMA after long packet gap
  uint8_t vibWindowSize = 4;           // Fallback sliding window size (4 * 5s = 20s)
  uint8_t vibOnMinHits = 2;            // Fallback minimum hits
  uint32_t acVibOffGraceMs = 15000;    // Fallback vib=0 grace
  uint32_t tempTrendWindowMs = 120000; // Diagnostic cooling trend window (2 min)

  // HC-SR04 doorway baseline & event detection (aligned with AirtomicMLModel.h)
  DoorTriggerMode doorTriggerMode = DoorTriggerMode::SHORTER_ONLY;
  float doorBaselineCm = -1.0f;                                   // <=0 enables auto-calibration
  float doorMaxAutoBaselineCm = 160.0f;                           // Cap upward boot recovery
  uint32_t doorBootRecoveryWindowMs = 60000;                      // Post-boot recovery window
  float doorTriggerDeltaCm = airtomic_ml::kDoorTriggerDeltaCm;    // 30 cm (rejects night echo noise)
  float doorNoiseMarginCm = airtomic_ml::kDoorNoiseMarginCm;      // 8 cm EMA deadband
  uint32_t doorExitGraceMs =
      static_cast<uint32_t>(airtomic_ml::kDoorExitGraceSec * 1000.0f);   // 15s
  uint32_t doorAjarTimeoutMs =
      static_cast<uint32_t>(airtomic_ml::kDoorAjarTimeoutSec * 1000.0f); // 120s

  // Legacy BLE fields retained for backward API compatibility (unused by ML models)
  float bleEmaAlpha = 0.4f;
  int16_t blePresentThresholdDbm = -82;
  int16_t bleAbsentThresholdDbm = -92;
  uint32_t bleLostTimeoutMs = 45000;

  // Temporal scaling & human light-toggle tracking
  uint32_t awakeHoldMs = 60000;
  uint32_t stillTransitionMs =
      static_cast<uint32_t>(airtomic_ml::kStillTransitionSec * 1000.0f); // 180s (scales log_idle_ratio)
  uint32_t noDoorLongIdleMs = 900000;
  uint32_t darkAbsentAfterDoorMs = 90000;
  uint32_t lightHumanToggleWindowMs = 45000;

  // Safety gating & Auto-Off confirmation / verification
  float softmaxTemp = 2.0f;          // Retained for API compatibility
  float absentScoreMargin = 0.8f;    // Retained for API compatibility
  uint8_t absentDebounceSamples = 2; // Require 2 consecutive ML ABSENT ticks (~10s) to avoid door-entry flicker
  float minAutoOffConf = 0.75f;      // Minimum ML ABSENT probability to arm alert/auto-off
  uint32_t alertDelayMs = 60000;     // Alert Discord after 60s of confident ABSENT + wasting energy
  uint32_t absentConfirmMs = 180000; // Auto-off Servo after 3 min of continuous confident ABSENT
  uint32_t verifyWaitMs = 45000;     // Wait for vent warming / light off before checking verification
  uint32_t autoOffCooldownMs = 60000;
  uint8_t maxAutoOffRetries = 2;

  static RuleAIConfig roomDefault() { return RuleAIConfig{}; }

  // Fast timings for live demo / testing (without waiting 3+ minutes)
  static RuleAIConfig demoFast() {
    RuleAIConfig c;
    c.acOnDebounceSamples = 3;
    c.acOffDebounceSamples = 3;
    c.dhtNanHoldTimeoutMs = 15000;
    c.acVibOffGraceMs = 8000;
    c.tempTrendWindowMs = 30000;
    c.doorBootRecoveryWindowMs = 45000;
    c.doorExitGraceMs = 10000;
    c.doorAjarTimeoutMs = 30000;
    c.bleLostTimeoutMs = 15000;
    c.awakeHoldMs = 15000;
    c.stillTransitionMs = 25000;
    c.noDoorLongIdleMs = 60000;
    c.darkAbsentAfterDoorMs = 20000;
    c.lightHumanToggleWindowMs = 15000;
    c.alertDelayMs = 15000;
    c.absentConfirmMs = 30000;
    c.verifyWaitMs = 25000;
    c.autoOffCooldownMs = 30000;
    return c;
  }
};

struct RoomDecision {
  RoomState state = RoomState::AWAKE;
  float confidence = 0.0f; // 0.0 .. 0.99 (winning class ML probability)
  bool acOn = false;
  bool lightOn = false;
  bool wastingEnergy = false;
  bool doorOpenTooLong = false;
  bool shouldAlert = false;
  bool shouldTurnOffAc = false;
  bool shouldTurnOffLight = false;
  VerificationStatus verification = VerificationStatus::NONE;

  uint32_t absentDurationMs = 0;
  float scoreAwake = 0.0f;    // ML P(AWAKE)
  float scoreSleeping = 0.0f; // ML P(SLEEPING)
  float scoreAbsent = 0.0f;   // ML P(ABSENT)
  float doorBaselineCm = -1.0f;
  float smoothedRssi = -127.0f;
  uint32_t activeRules = RULE_NONE;
};

const char *roomStateToString(RoomState state);
const char *verificationStatusToString(VerificationStatus status);

class AirtomicRuleEngine {
 public:
  static constexpr uint8_t kMaxVibHistory = 16;
  static constexpr uint8_t kAcHistCapacity = airtomic_ml::kAcLag120 + 1;

  explicit AirtomicRuleEngine(const RuleAIConfig &config = RuleAIConfig::roomDefault());

  void reset();
  void setConfig(const RuleAIConfig &config);
  const RuleAIConfig &config() const { return cfg_; }

  // Call for each new reading (every ~5s from SensorNode + Gateway local sensors).
  // Maintain one AirtomicRuleEngine instance per node_id (SN01, SN02, SN03...).
  RoomDecision update(const SensorInput &input);

  // Inform the engine when Gateway triggered an AUTO-OFF servo press, starting verification.
  void notifyAutoOffTriggered(bool targetedAc, bool targetedLight, uint64_t timestampMs);

  // Inform the engine when a MANUAL/REMOTE OFF command from the Dashboard (/cmd/<node_id>) was
  // executed, suppressing false RULE_LIGHT_HUMAN_TOGGLED without consuming auto-off retries.
  void notifyRemoteOffTriggered(bool targetedAc, bool targetedLight, uint64_t timestampMs);

  // Latest Model 2 probability P(AC == ON) for diagnostics/testing.
  float lastAcProbability() const { return lastAcProba_; }

 private:
  void updateAppliances(const SensorInput &input);
  void updateDoor(const SensorInput &input);
  void updateBle(const SensorInput &input);
  void updateMotion(const SensorInput &input);
  void updateVerificationAndActions(const SensorInput &input, RoomDecision &out);

  void resetAcMlHistory();
  void resetVibHistory();
  void resetPirHistory();

  float pirRingMean(uint8_t window) const;
  float acRingLagDiff(const float ring[kAcHistCapacity], float curVal, uint8_t lag) const;

  RuleAIConfig cfg_;
  bool initialized_ = false;
  uint64_t firstSeenMs_ = 0;

  // Appliance states (Light hysteresis + Model 2 DHT11 AC ML + SW-420 fallback)
  bool acOn_ = false;
  bool lightOn_ = false;
  float lastAcProba_ = 0.0f;
  uint8_t acOnStreak_ = 0;
  uint8_t acOffStreak_ = 0;

  float tempHistory_[kAcHistCapacity] = {};
  float humHistory_[kAcHistCapacity] = {};
  uint8_t acWriteIdx_ = 0;
  uint8_t acSampleCount_ = 0;
  bool tempEmaInitialized_ = false;
  float tempEma30_ = 25.0f;
  float humEma30_ = 50.0f;
  bool hasLastValidDht_ = false;
  uint64_t lastValidDhtMs_ = 0;

  uint8_t vibHistory_[kMaxVibHistory] = {};
  uint8_t vibWriteIdx_ = 0;
  uint8_t vibSampleCount_ = 0;
  bool hasLastVibSample_ = false;
  uint64_t lastVibSampleMs_ = 0;
  bool hasLastVibOne_ = false;
  uint64_t lastVibOneMs_ = 0;

  bool hasTempAnchor_ = false;
  float tempAnchorC_ = NAN;
  uint64_t tempAnchorMs_ = 0;
  float lastTempDeltaC_ = 0.0f;

  // Human light interaction tracking
  bool hasLastLightToggle_ = false;
  uint64_t lastHumanLightToggleMs_ = 0;
  bool lastLightToggleWasOn_ = false;
  bool suppressLightToggleValid_ = false;
  uint64_t suppressLightToggleStartMs_ = 0;

  // PIR motion tracking + causal sliding window for Model 1 (Status)
  bool hasEverSeenMotion_ = false;
  uint64_t lastMotionMs_ = 0;
  bool pirReady_ = false;
  uint64_t pirReadyAtMs_ = 0;
  uint8_t pirHistory_[airtomic_ml::kPirWinLong] = {};
  uint8_t pirWriteIdx_ = 0;
  uint8_t pirSampleCount_ = 0;
  bool hasLastValidPir_ = false;
  uint64_t lastValidPirMs_ = 0;

  // Doorway (HC-SR04) tracking
  float doorBaselineCm_ = -1.0f;
  float lastDoorDropCm_ = 0.0f;
  uint8_t doorInitCount_ = 0;
  float doorInitSamples_[3] = {};
  uint8_t doorHigherCount_ = 0;
  float doorHigherSamples_[3] = {};
  bool doorCurrentlyDeviated_ = false;
  uint64_t doorDeviationStartMs_ = 0;
  bool hasDoorEvent_ = false;
  uint64_t lastDoorEventMs_ = 0;
  bool motionConfirmedAfterDoor_ = true; // Safe default until an unconfirmed door event occurs

  // Deprecated BLE fields (kept for API compatibility)
  float smoothedRssi_ = -127.0f;

  // Temporal ABSENT & actuation verification (Safety Guard)
  uint8_t consecutiveMlAbsent_ = 0;
  bool inAbsentState_ = false;
  uint64_t absentStartedMs_ = 0;
  bool inConfidentAbsent_ = false;
  uint64_t confidentAbsentStartedMs_ = 0;
  bool alertSentForCurrentAbsence_ = false;

  VerificationStatus verification_ = VerificationStatus::NONE;
  bool verifyTargetAc_ = false;
  bool verifyTargetLight_ = false;
  bool acVerifiedOff_ = false;
  bool lightVerifiedOff_ = false;
  uint64_t lastAutoOffAttemptMs_ = 0;
  bool hasAutoOffAttempt_ = false;
  uint8_t autoOffRetryCount_ = 0;
};

} // namespace airtomic_ai
