#include "AirtomicRuleAI.h"

#include <algorithm>
#include <limits>

namespace airtomic_ai {

namespace {

float clampf(float v, float lo, float hi) {
  return (v < lo) ? lo : ((v > hi) ? hi : v);
}

uint64_t elapsedMs(uint64_t nowMs, uint64_t thenMs) {
  return (nowMs >= thenMs) ? (nowMs - thenMs) : 0ULL;
}

uint32_t clampToUint32(uint64_t v) {
  return (v > std::numeric_limits<uint32_t>::max())
             ? std::numeric_limits<uint32_t>::max()
             : static_cast<uint32_t>(v);
}

float medianOf3(float a, float b, float c) {
  const float lo = std::min(a, std::min(b, c));
  const float hi = std::max(a, std::max(b, c));
  return (a + b + c) - lo - hi;
}

} // namespace

const char *roomStateToString(RoomState state) {
  switch (state) {
    case RoomState::AWAKE:
      return "AWAKE";
    case RoomState::SLEEPING:
      return "SLEEPING";
    case RoomState::ABSENT:
      return "ABSENT";
  }
  return "AWAKE";
}

const char *verificationStatusToString(VerificationStatus status) {
  switch (status) {
    case VerificationStatus::NONE:
      return "NONE";
    case VerificationStatus::PENDING:
      return "PENDING";
    case VerificationStatus::VERIFIED_OFF:
      return "VERIFIED_OFF";
    case VerificationStatus::RETRY_NEEDED:
      return "RETRY_NEEDED";
    case VerificationStatus::FAILED_MAX_RETRIES:
      return "FAILED_MAX_RETRIES";
  }
  return "NONE";
}

AirtomicRuleEngine::AirtomicRuleEngine(const RuleAIConfig &config) : cfg_(config) {
  reset();
}

void AirtomicRuleEngine::reset() {
  initialized_ = false;
  firstSeenMs_ = 0;

  acOn_ = false;
  lightOn_ = false;
  resetAcMlHistory();
  hasLastValidDht_ = false;
  lastValidDhtMs_ = 0;

  resetVibHistory();

  hasLastLightToggle_ = false;
  lastHumanLightToggleMs_ = 0;
  lastLightToggleWasOn_ = false;
  suppressLightToggleValid_ = false;
  suppressLightToggleStartMs_ = 0;

  hasEverSeenMotion_ = false;
  lastMotionMs_ = 0;
  pirReady_ = false;
  pirReadyAtMs_ = 0;
  resetPirHistory();
  hasLastValidPir_ = false;
  lastValidPirMs_ = 0;

  doorBaselineCm_ = (cfg_.doorBaselineCm > 0.0f) ? cfg_.doorBaselineCm : -1.0f;
  lastDoorDropCm_ = 0.0f;
  doorInitCount_ = 0;
  doorInitSamples_[0] = 0.0f;
  doorInitSamples_[1] = 0.0f;
  doorInitSamples_[2] = 0.0f;
  doorHigherCount_ = 0;
  doorHigherSamples_[0] = 0.0f;
  doorHigherSamples_[1] = 0.0f;
  doorHigherSamples_[2] = 0.0f;
  doorCurrentlyDeviated_ = false;
  doorDeviationStartMs_ = 0;
  hasDoorEvent_ = false;
  lastDoorEventMs_ = 0;
  motionConfirmedAfterDoor_ = true;

  smoothedRssi_ = -127.0f;

  consecutiveMlAbsent_ = 0;
  inAbsentState_ = false;
  absentStartedMs_ = 0;
  inConfidentAbsent_ = false;
  confidentAbsentStartedMs_ = 0;
  alertSentForCurrentAbsence_ = false;

  verification_ = VerificationStatus::NONE;
  verifyTargetAc_ = false;
  verifyTargetLight_ = false;
  acVerifiedOff_ = false;
  lightVerifiedOff_ = false;
  lastAutoOffAttemptMs_ = 0;
  hasAutoOffAttempt_ = false;
  autoOffRetryCount_ = 0;
}

void AirtomicRuleEngine::setConfig(const RuleAIConfig &config) {
  const uint8_t prevWindow = cfg_.vibWindowSize;
  cfg_ = config;
  if (cfg_.doorBaselineCm > 0.0f) {
    doorBaselineCm_ = cfg_.doorBaselineCm;
  }
  if (cfg_.vibWindowSize != prevWindow) {
    resetVibHistory();
  }
}

void AirtomicRuleEngine::resetAcMlHistory() {
  lastAcProba_ = 0.0f;
  acOnStreak_ = 0;
  acOffStreak_ = 0;
  std::fill(tempHistory_, tempHistory_ + kAcHistCapacity, 0.0f);
  std::fill(humHistory_, humHistory_ + kAcHistCapacity, 0.0f);
  acWriteIdx_ = 0;
  acSampleCount_ = 0;
  tempEmaInitialized_ = false;
  tempEma30_ = 25.0f;
  humEma30_ = 50.0f;
  hasTempAnchor_ = false;
  tempAnchorC_ = NAN;
  tempAnchorMs_ = 0;
  lastTempDeltaC_ = 0.0f;
}

void AirtomicRuleEngine::resetVibHistory() {
  std::fill(vibHistory_, vibHistory_ + kMaxVibHistory, 0);
  vibWriteIdx_ = 0;
  vibSampleCount_ = 0;
  hasLastVibSample_ = false;
  lastVibSampleMs_ = 0;
  hasLastVibOne_ = false;
  lastVibOneMs_ = 0;
}

void AirtomicRuleEngine::resetPirHistory() {
  std::fill(pirHistory_, pirHistory_ + airtomic_ml::kPirWinLong, 0);
  pirWriteIdx_ = 0;
  pirSampleCount_ = 0;
}

void AirtomicRuleEngine::notifyAutoOffTriggered(bool targetedAc, bool targetedLight,
                                                uint64_t timestampMs) {
  if (!targetedAc && !targetedLight) {
    return;
  }
  hasAutoOffAttempt_ = true;
  lastAutoOffAttemptMs_ = timestampMs;
  verifyTargetAc_ = targetedAc;
  verifyTargetLight_ = targetedLight;
  if (targetedAc) {
    acVerifiedOff_ = false;
  }
  if (targetedLight) {
    lightVerifiedOff_ = false;
  }
  verification_ = VerificationStatus::PENDING;
  if (autoOffRetryCount_ < 255) {
    ++autoOffRetryCount_;
  }
  if (targetedLight) {
    suppressLightToggleValid_ = true;
    suppressLightToggleStartMs_ = timestampMs;
  }
}

void AirtomicRuleEngine::notifyRemoteOffTriggered(bool targetedAc, bool targetedLight,
                                                  uint64_t timestampMs) {
  (void)targetedAc;
  if (targetedLight) {
    suppressLightToggleValid_ = true;
    suppressLightToggleStartMs_ = timestampMs;
  }
}

float AirtomicRuleEngine::pirRingMean(uint8_t window) const {
  const uint8_t cap = airtomic_ml::kPirWinLong;
  const uint8_t cnt = std::min(pirSampleCount_, window);
  if (cnt == 0) {
    return 0.0f;
  }
  uint16_t sum = 0;
  for (uint8_t k = 0; k < cnt; ++k) {
    const uint8_t idx = static_cast<uint8_t>((pirWriteIdx_ + cap - 1 - k) % cap);
    sum = static_cast<uint16_t>(sum + pirHistory_[idx]);
  }
  return static_cast<float>(sum) / static_cast<float>(cnt);
}

float AirtomicRuleEngine::acRingLagDiff(const float ring[kAcHistCapacity], float curVal,
                                        uint8_t lag) const {
  if (acSampleCount_ <= lag) {
    return 0.0f;
  }
  const uint8_t curIdx =
      static_cast<uint8_t>((acWriteIdx_ + kAcHistCapacity - 1) % kAcHistCapacity);
  const uint8_t pastIdx =
      static_cast<uint8_t>((curIdx + kAcHistCapacity - lag) % kAcHistCapacity);
  return curVal - ring[pastIdx];
}

void AirtomicRuleEngine::updateAppliances(const SensorInput &input) {
  const uint64_t nowMs = input.timestampMs;

  // 1. Light ON/OFF via calibrated hysteresis (BH1750 lux if valid, else LDR lightRaw)
  const bool prevLightOn = lightOn_;
  bool lightEvaluated = false;
  if (input.lux >= 0.0f && std::isfinite(input.lux)) {
    lightEvaluated = true;
    if (!lightOn_ && input.lux >= cfg_.luxOnThreshold) {
      lightOn_ = true;
    } else if (lightOn_ && input.lux <= cfg_.luxOffThreshold) {
      lightOn_ = false;
    }
  } else if (input.lightRaw >= 0 && input.lightRaw <= 4095) {
    lightEvaluated = true;
    const int effectiveRaw = cfg_.lightInverted ? (4095 - input.lightRaw) : input.lightRaw;
    if (!lightOn_ && effectiveRaw >= cfg_.lightRawOnThreshold) {
      lightOn_ = true;
    } else if (lightOn_ && effectiveRaw <= cfg_.lightRawOffThreshold) {
      lightOn_ = false;
    }
  }

  if (lightEvaluated && initialized_ && lightOn_ != prevLightOn) {
    const bool suppressed =
        !lightOn_ && suppressLightToggleValid_ && (nowMs >= suppressLightToggleStartMs_) &&
        (elapsedMs(nowMs, suppressLightToggleStartMs_) <= cfg_.lightHumanToggleWindowMs);
    suppressLightToggleValid_ = false;
    if (!suppressed) {
      hasLastLightToggle_ = true;
      lastHumanLightToggleMs_ = nowMs;
      lastLightToggleWasOn_ = lightOn_;
    }
  }

  // 2. AC ON/OFF via Model 2 (On-Device Logistic Regression on DHT11 temp EMA + causal deltas)
  const bool dhtValid = std::isfinite(input.tempC) && std::isfinite(input.humPct);
  bool dhtFaultTimedOut = false;
  if (cfg_.useMlAcModel && airtomic_ml::kHasTrainedAcModel) {
    if (dhtValid) {
      // Reset stale sample-indexed ring buffers/EMA if packets dropped for longer than sensorGapResetMs.
      if (hasLastValidDht_ && cfg_.sensorGapResetMs > 0 &&
          elapsedMs(nowMs, lastValidDhtMs_) >= cfg_.sensorGapResetMs) {
        resetAcMlHistory();
      }
      hasLastValidDht_ = true;
      lastValidDhtMs_ = nowMs;

      // Clear fallback vibration buffer while DHT11 is healthy so any later fallback starts fresh.
      if (vibSampleCount_ > 0 || hasLastVibOne_ || hasLastVibSample_) {
        resetVibHistory();
      }

      if (!tempEmaInitialized_) {
        tempEma30_ = input.tempC;
        humEma30_ = input.humPct;
        tempEmaInitialized_ = true;
      } else {
        tempEma30_ = airtomic_ml::kAcTempEmaAlpha * input.tempC +
                     (1.0f - airtomic_ml::kAcTempEmaAlpha) * tempEma30_;
        humEma30_ = airtomic_ml::kAcTempEmaAlpha * input.humPct +
                    (1.0f - airtomic_ml::kAcTempEmaAlpha) * humEma30_;
      }

      tempHistory_[acWriteIdx_] = tempEma30_;
      humHistory_[acWriteIdx_] = humEma30_;
      acWriteIdx_ = static_cast<uint8_t>((acWriteIdx_ + 1) % kAcHistCapacity);
      if (acSampleCount_ < kAcHistCapacity) {
        ++acSampleCount_;
      }

      const float acFeat[airtomic_ml::kAcNumFeatures] = {
          tempEma30_,
          acRingLagDiff(tempHistory_, tempEma30_, airtomic_ml::kAcLag15),
          acRingLagDiff(tempHistory_, tempEma30_, airtomic_ml::kAcLag30),
          acRingLagDiff(tempHistory_, tempEma30_, airtomic_ml::kAcLag60),
          acRingLagDiff(tempHistory_, tempEma30_, airtomic_ml::kAcLag120),
          acRingLagDiff(humHistory_, humEma30_, airtomic_ml::kAcLag120),
      };

      lastAcProba_ = airtomic_ml::predictAcOnProba(acFeat);
      if (acSampleCount_ == 1) {
        // Immediate boot-time / post-gap classification before hysteresis/debounce latches
        acOn_ = (lastAcProba_ >= 0.5f);
        acOnStreak_ = 0;
        acOffStreak_ = 0;
      } else if (!acOn_) {
        acOffStreak_ = 0;
        if (lastAcProba_ >= cfg_.acProbaOnThreshold) {
          if (acOnStreak_ < 255) {
            ++acOnStreak_;
          }
          const uint8_t reqOn = std::max<uint8_t>(1, cfg_.acOnDebounceSamples);
          if (acOnStreak_ >= reqOn) {
            acOn_ = true;
            acOnStreak_ = 0;
          }
        } else {
          acOnStreak_ = 0;
        }
      } else {
        acOnStreak_ = 0;
        if (lastAcProba_ <= cfg_.acProbaOffThreshold) {
          if (acOffStreak_ < 255) {
            ++acOffStreak_;
          }
          const uint8_t reqOff = std::max<uint8_t>(1, cfg_.acOffDebounceSamples);
          if (acOffStreak_ >= reqOff) {
            acOn_ = false;
            acOffStreak_ = 0;
          }
        } else {
          acOffStreak_ = 0;
        }
      }
      return;
    }

    if (acSampleCount_ > 0) {
      // Transient DHT11 read error (NaN): hold last known ML AC state up to dhtNanHoldTimeoutMs.
      if (hasLastValidDht_ && elapsedMs(nowMs, lastValidDhtMs_) < cfg_.dhtNanHoldTimeoutMs) {
        return;
      }
      // Prolonged DHT11 outage: discard stale ML buffers so recovery starts fresh and fall back.
      resetAcMlHistory();
      dhtFaultTimedOut = true;
    }
  }

  // Fallback AC detection via debounced SW-420 vibration when DHT11 is disconnected/timed-out
  if (input.vib == 0 || input.vib == 1) {
    if (hasLastVibSample_ && cfg_.sensorGapResetMs > 0 &&
        elapsedMs(nowMs, lastVibSampleMs_) >= cfg_.sensorGapResetMs) {
      resetVibHistory();
    }
    hasLastVibSample_ = true;
    lastVibSampleMs_ = nowMs;

    const uint8_t maxWindow = kMaxVibHistory;
    const uint8_t window =
        std::max<uint8_t>(1, std::min<uint8_t>(cfg_.vibWindowSize, maxWindow));
    vibHistory_[vibWriteIdx_] = static_cast<uint8_t>(input.vib);
    vibWriteIdx_ = static_cast<uint8_t>((vibWriteIdx_ + 1) % window);
    if (vibSampleCount_ < window) {
      ++vibSampleCount_;
    }

    uint8_t hits = 0;
    for (uint8_t i = 0; i < vibSampleCount_; ++i) {
      hits = static_cast<uint8_t>(hits + vibHistory_[i]);
    }

    if (input.vib == 1) {
      hasLastVibOne_ = true;
      lastVibOneMs_ = nowMs;
    }

    const uint8_t requiredHits = std::max<uint8_t>(1, std::min<uint8_t>(cfg_.vibOnMinHits, window));
    if (!acOn_ && hits >= requiredHits) {
      acOn_ = true;
    } else if (acOn_) {
      const bool timedOut =
          !hasLastVibOne_ || (elapsedMs(nowMs, lastVibOneMs_) >= cfg_.acVibOffGraceMs);
      if (timedOut && input.vib == 0) {
        acOn_ = false;
      }
    }
  } else if (dhtFaultTimedOut) {
    // Both DHT11 (timed out) and SW-420 (invalid) are unavailable: fail-safe OFF so acOn_ cannot
    // stay latched true forever and trigger blind AC servo presses.
    acOn_ = false;
  }
}

void AirtomicRuleEngine::updateDoor(const SensorInput &input) {
  const uint64_t nowMs = input.timestampMs;
  lastDoorDropCm_ = 0.0f;

  const bool distValid =
      std::isfinite(input.distCm) && input.distCm >= 2.0f && input.distCm <= 400.0f;
  if (!distValid) {
    return;
  }

  if (doorBaselineCm_ <= 0.0f) {
    doorInitSamples_[doorInitCount_++] = input.distCm;
    if (doorInitCount_ >= 3) {
      doorBaselineCm_ =
          medianOf3(doorInitSamples_[0], doorInitSamples_[1], doorInitSamples_[2]);
    }
    return;
  }

  const float drop = doorBaselineCm_ - input.distCm;
  const float absDelta = std::fabs(drop);
  lastDoorDropCm_ = (drop > 0.0f) ? drop : 0.0f;

  const bool triggered = (cfg_.doorTriggerMode == DoorTriggerMode::SHORTER_ONLY)
                             ? (drop >= cfg_.doorTriggerDeltaCm)
                             : (absDelta >= cfg_.doorTriggerDeltaCm);

  if (triggered) {
    doorHigherCount_ = 0;
    if (!doorCurrentlyDeviated_) {
      doorCurrentlyDeviated_ = true;
      doorDeviationStartMs_ = nowMs;
      hasDoorEvent_ = true;
      lastDoorEventMs_ = nowMs;
      motionConfirmedAfterDoor_ = false;
    } else if (elapsedMs(nowMs, doorDeviationStartMs_) < cfg_.doorAjarTimeoutMs) {
      // Door is still actively open (e.g. putting on shoes): keep refreshing lastDoorEventMs.
      lastDoorEventMs_ = nowMs;
      motionConfirmedAfterDoor_ = false;
    }
  } else {
    doorCurrentlyDeviated_ = false;
    if (cfg_.doorBaselineCm <= 0.0f) {
      if (absDelta <= cfg_.doorNoiseMarginCm) {
        doorHigherCount_ = 0;
        doorBaselineCm_ = 0.05f * input.distCm + 0.95f * doorBaselineCm_;
      } else if (cfg_.doorTriggerMode == DoorTriggerMode::SHORTER_ONLY &&
                 (input.distCm - doorBaselineCm_) > cfg_.doorNoiseMarginCm &&
                 elapsedMs(nowMs, firstSeenMs_) <= cfg_.doorBootRecoveryWindowMs &&
                 input.distCm <= cfg_.doorMaxAutoBaselineCm) {
        doorHigherSamples_[doorHigherCount_++] = input.distCm;
        if (doorHigherCount_ >= 3) {
          doorBaselineCm_ =
              medianOf3(doorHigherSamples_[0], doorHigherSamples_[1], doorHigherSamples_[2]);
          doorHigherCount_ = 0;
        }
      } else {
        doorHigherCount_ = 0;
      }
    }
  }
}

void AirtomicRuleEngine::updateMotion(const SensorInput &input) {
  const uint64_t nowMs = input.timestampMs;
  if (input.pir < 0) {
    pirReady_ = false;
    return;
  }

  if (!pirReady_) {
    pirReady_ = true;
    pirReadyAtMs_ = nowMs;
  }

  // Reset stale sample-indexed PIR history if packets dropped for longer than sensorGapResetMs.
  if (hasLastValidPir_ && cfg_.sensorGapResetMs > 0 &&
      elapsedMs(nowMs, lastValidPirMs_) >= cfg_.sensorGapResetMs) {
    resetPirHistory();
  }
  hasLastValidPir_ = true;
  lastValidPirMs_ = nowMs;

  const uint8_t pBin = (input.pir == 1) ? 1u : 0u;
  if (pBin == 1u) {
    hasEverSeenMotion_ = true;
    lastMotionMs_ = nowMs;
    if (!hasDoorEvent_ || elapsedMs(nowMs, lastDoorEventMs_) > cfg_.doorExitGraceMs) {
      motionConfirmedAfterDoor_ = true;
    }
  }

  pirHistory_[pirWriteIdx_] = pBin;
  pirWriteIdx_ = static_cast<uint8_t>((pirWriteIdx_ + 1) % airtomic_ml::kPirWinLong);
  if (pirSampleCount_ < airtomic_ml::kPirWinLong) {
    ++pirSampleCount_;
  }
}

void AirtomicRuleEngine::updateBle(const SensorInput &input) {
  // BLE scanner permanently disabled per hardware decision (5 wired sensors satisfy M1).
  (void)input;
  smoothedRssi_ = -127.0f;
}

void AirtomicRuleEngine::updateVerificationAndActions(const SensorInput &input, RoomDecision &out) {
  const uint64_t nowMs = input.timestampMs;

  if (out.state == RoomState::ABSENT) {
    if (!inAbsentState_) {
      inAbsentState_ = true;
      absentStartedMs_ = nowMs;
      alertSentForCurrentAbsence_ = false;
    }
    out.absentDurationMs = clampToUint32(elapsedMs(nowMs, absentStartedMs_));

    if (out.confidence >= cfg_.minAutoOffConf) {
      if (!inConfidentAbsent_) {
        inConfidentAbsent_ = true;
        confidentAbsentStartedMs_ = nowMs;
      }
    } else {
      inConfidentAbsent_ = false;
    }
  } else {
    inAbsentState_ = false;
    inConfidentAbsent_ = false;
    out.absentDurationMs = 0;
    alertSentForCurrentAbsence_ = false;

    if (out.state == RoomState::AWAKE) {
      verification_ = VerificationStatus::NONE;
      verifyTargetAc_ = false;
      verifyTargetLight_ = false;
      acVerifiedOff_ = false;
      lightVerifiedOff_ = false;
      autoOffRetryCount_ = 0;
    } else {
      if (verification_ == VerificationStatus::PENDING ||
          verification_ == VerificationStatus::RETRY_NEEDED ||
          verification_ == VerificationStatus::VERIFIED_OFF) {
        verification_ = VerificationStatus::NONE;
      }
      if (!acOn_ && !lightOn_) {
        verification_ = VerificationStatus::NONE;
        autoOffRetryCount_ = 0;
      }
    }
  }

  if (verification_ == VerificationStatus::FAILED_MAX_RETRIES && !acOn_ && !lightOn_) {
    verification_ = VerificationStatus::NONE;
    autoOffRetryCount_ = 0;
  }

  if (verification_ == VerificationStatus::PENDING && hasAutoOffAttempt_) {
    if (verifyTargetAc_ && !acOn_) {
      acVerifiedOff_ = true;
    }
    if (verifyTargetLight_ && !lightOn_) {
      lightVerifiedOff_ = true;
    }
    const bool acCleared = !verifyTargetAc_ || acVerifiedOff_;
    const bool lightCleared = !verifyTargetLight_ || lightVerifiedOff_;
    if (acCleared && lightCleared) {
      verification_ = VerificationStatus::VERIFIED_OFF;
    } else if (elapsedMs(nowMs, lastAutoOffAttemptMs_) >= cfg_.verifyWaitMs) {
      if (autoOffRetryCount_ < cfg_.maxAutoOffRetries) {
        verification_ = VerificationStatus::RETRY_NEEDED;
      } else {
        verification_ = VerificationStatus::FAILED_MAX_RETRIES;
      }
    }
  }

  out.verification = verification_;

  const bool safeToAct =
      (out.state == RoomState::ABSENT) && out.wastingEnergy &&
      (out.confidence >= cfg_.minAutoOffConf) && (input.pir >= 0) && inConfidentAbsent_;

  if (!safeToAct) {
    return;
  }

  const uint64_t confidentAbsentMs = elapsedMs(nowMs, confidentAbsentStartedMs_);

  if (!alertSentForCurrentAbsence_ && confidentAbsentMs >= cfg_.alertDelayMs) {
    out.shouldAlert = true;
    alertSentForCurrentAbsence_ = true;
  }

  const bool blockedByStatus = (verification_ == VerificationStatus::PENDING) ||
                               (verification_ == VerificationStatus::FAILED_MAX_RETRIES);
  const uint32_t effectiveCooldownMs = std::max(cfg_.autoOffCooldownMs, cfg_.verifyWaitMs);
  const bool cooldownOk =
      !hasAutoOffAttempt_ || (elapsedMs(nowMs, lastAutoOffAttemptMs_) >= effectiveCooldownMs);

  if (!blockedByStatus && cooldownOk && confidentAbsentMs >= cfg_.absentConfirmMs) {
    out.shouldTurnOffAc = acOn_ && !acVerifiedOff_;
    out.shouldTurnOffLight = lightOn_ && !lightVerifiedOff_;
  }
}

RoomDecision AirtomicRuleEngine::update(const SensorInput &input) {
  const uint64_t nowMs = input.timestampMs;
  if (!initialized_) {
    firstSeenMs_ = nowMs;
  }

  updateAppliances(input);
  updateDoor(input);
  updateMotion(input);
  updateBle(input);

  initialized_ = true;

  RoomDecision out;
  out.acOn = acOn_;
  out.lightOn = lightOn_;
  out.doorBaselineCm = doorBaselineCm_;
  out.smoothedRssi = smoothedRssi_;

  if (doorCurrentlyDeviated_ &&
      elapsedMs(nowMs, doorDeviationStartMs_) >= cfg_.doorAjarTimeoutMs) {
    out.doorOpenTooLong = true;
    out.activeRules |= RULE_DOOR_OPEN_TOO_LONG;
  }

  // Track multi-minute DHT temperature delta for diagnostic telemetry
  if (std::isfinite(input.tempC)) {
    if (!hasTempAnchor_) {
      hasTempAnchor_ = true;
      tempAnchorC_ = input.tempC;
      tempAnchorMs_ = nowMs;
      lastTempDeltaC_ = 0.0f;
    } else if (elapsedMs(nowMs, tempAnchorMs_) >= cfg_.tempTrendWindowMs) {
      lastTempDeltaC_ = input.tempC - tempAnchorC_;
      tempAnchorC_ = input.tempC;
      tempAnchorMs_ = nowMs;
    }
    if (acOn_ && lastTempDeltaC_ <= -0.5f) {
      out.activeRules |= RULE_TEMP_AC_COOLING;
    }
  }

  if (hasLastLightToggle_ &&
      elapsedMs(nowMs, lastHumanLightToggleMs_) <= cfg_.lightHumanToggleWindowMs) {
    out.activeRules |= RULE_LIGHT_HUMAN_TOGGLED;
  }

  // Hardware Safety Guard: HC-SR501 warm-up (first 60s) blocks ML ABSENT / Auto-Off
  if (!pirReady_ || input.pir < 0) {
    consecutiveMlAbsent_ = 0;
    out.state = RoomState::AWAKE;
    out.confidence = 0.0f;
    out.scoreAwake = 1.0f;
    out.scoreSleeping = 0.0f;
    out.scoreAbsent = 0.0f;
    out.activeRules |= RULE_PIR_WARMUP;
    out.wastingEnergy = false;
    updateVerificationAndActions(input, out);
    return out;
  }

  // Build exact 7-feature causal vector for Model 1 (PIR + Doorway ONLY)
  const uint64_t refMs = hasEverSeenMotion_ ? lastMotionMs_ : pirReadyAtMs_;
  const uint64_t timeSinceMotionMs = elapsedMs(nowMs, refMs);
  const float secSincePir = static_cast<float>(timeSinceMotionMs) / 1000.0f;
  const float stillSec = (cfg_.stillTransitionMs > 0)
                             ? (static_cast<float>(cfg_.stillTransitionMs) / 1000.0f)
                             : airtomic_ml::kStillTransitionSec;
  const float idleRatio = std::min(secSincePir / stillSec, airtomic_ml::kIdleRatioCap);
  const float logIdleRatio = std::log1p(idleRatio * 10.0f);

  const bool unconfirmedExit =
      hasDoorEvent_ && !motionConfirmedAfterDoor_ && !out.doorOpenTooLong && (input.pir == 0);
  const float doorDeltaNorm =
      std::min(std::max(0.0f, lastDoorDropCm_), airtomic_ml::kDoorDeltaCapCm) /
      airtomic_ml::kDoorDeltaCapCm;

  // Informational diagnostic flags (NOT used for classification)
  if (input.pir == 1 || timeSinceMotionMs <= cfg_.awakeHoldMs) {
    out.activeRules |= RULE_PIR_ACTIVE;
  }
  if (hasDoorEvent_ && elapsedMs(nowMs, lastDoorEventMs_) <= cfg_.doorExitGraceMs) {
    out.activeRules |= RULE_DOOR_EVENT_DETECTED;
  }
  if (unconfirmedExit) {
    out.activeRules |= RULE_DOOR_EXIT_UNCONFIRMED;
  } else if (hasDoorEvent_ && motionConfirmedAfterDoor_) {
    out.activeRules |= RULE_MOTION_AFTER_DOOR;
  }

  // ---- Model 1 On-Device ML Inference (Tiny MLP 7 -> 8 -> 3) ----
  const float statusFeatures[airtomic_ml::kStatusNumFeatures] = {
      (input.pir == 1) ? 1.0f : 0.0f,
      logIdleRatio,
      pirRingMean(airtomic_ml::kPirWinShort),
      pirRingMean(airtomic_ml::kPirWinMid),
      pirRingMean(airtomic_ml::kPirWinLong),
      unconfirmedExit ? 1.0f : 0.0f,
      doorDeltaNorm,
  };

  float proba[airtomic_ml::kStatusNumClasses] = {};
  airtomic_ml::predictRoomStateProba(statusFeatures, proba);

  out.scoreAwake = proba[0];
  out.scoreSleeping = proba[1];
  out.scoreAbsent = proba[2];

  // Safety tie-breaker favors human presence (AWAKE > SLEEPING > ABSENT), with
  // consecutive-sample debounce before entering ABSENT so a brief 5s pause while
  // walking through the doorway does not trigger premature Discord leave alerts.
  const bool rawAbsent = (proba[2] > proba[0]) && (proba[2] > proba[1]);
  if (rawAbsent) {
    if (consecutiveMlAbsent_ < 255) {
      ++consecutiveMlAbsent_;
    }
  } else {
    consecutiveMlAbsent_ = 0;
  }

  const uint8_t reqAbsent = std::max<uint8_t>(1, cfg_.absentDebounceSamples);
  if (rawAbsent && consecutiveMlAbsent_ >= reqAbsent) {
    out.state = RoomState::ABSENT;
    out.confidence = proba[2];
  } else if (proba[1] > proba[0]) {
    out.state = RoomState::SLEEPING;
    out.confidence = proba[1];
  } else {
    out.state = RoomState::AWAKE;
    out.confidence = proba[0];
  }
  out.confidence = clampf(out.confidence, 0.0f, 0.99f);

  out.wastingEnergy = (out.state == RoomState::ABSENT) && (out.acOn || out.lightOn);

  // Hand off ML predictions to Safety Guard / Auto-Off Verification layer
  updateVerificationAndActions(input, out);
  return out;
}

} // namespace airtomic_ai
