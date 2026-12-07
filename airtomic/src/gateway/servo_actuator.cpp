#include "servo_actuator.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cstring>

#include "messages.h"

namespace airtomic_servo {

namespace {

constexpr uint32_t kPwmFreqHz = 50;
constexpr uint8_t kPwmResolutionBits = 14;
constexpr uint32_t kPwmPeriodUs = 20000;
constexpr uint32_t kPwmMaxDuty = (1UL << kPwmResolutionBits) - 1;
constexpr size_t kServoQueueDepth = 4;
constexpr uint32_t kAbortPollSliceMs = 50;
// E1: highest app priority (4). This task drives a mechanical actuator and must cut PWM
// the moment a press times out (anti-stall) or E-Stop is engaged, even while the AI,
// Firebase or Discord tasks are busy. It sleeps on its queue almost all the time, so
// the top priority costs the other tasks nothing.
constexpr UBaseType_t kServoTaskPriority = 4;

// 360° (continuous rotation) SG90: the pulse sets SPEED, not angle. 1500 us = stop,
// below/above = spin one way/the other. A press = spin out, pause, spin back for timed periods.
// ponytail: open-loop timing drifts a little each press; a positional 180° SG90 + false fixes it.
constexpr bool kContinuousServo = true;
constexpr uint32_t kStopPulseUs = 1500;
// Calibration knobs: tune on the real servo until it turns ~90° out and lands back at rest.
constexpr int32_t kSpinOffsetUs = 300;    // speed: 1500 ± this. Negative = spin the other way.
// Per servo: [0] = AC (GPIO26), [1] = Light (GPIO25).
constexpr uint32_t kSpinOutMs[2] = {600, 200};    // time spinning toward the button
constexpr uint32_t kSpinBackMs[2] = {30, 200};   // time spinning back: lower if it overshoots, raise if short

// Hardware calibration defaults for DOIT ESP32 DevKit V1 Gateway
// (LDR=GPIO34, PIR=GPIO32, HC-SR04=GPIO27/33, AC Servo=GPIO26, Light Servo=GPIO25).
// Set pin = -1 to disable a channel when no physical servo is wired.
constexpr ChannelConfig kDefaultConfigs[2] = {
    // Target::Ac — push-and-return AC remote/breaker press on GPIO 26
    {
        /*pin=*/26,
        /*restAngleDeg=*/0,
        /*pressAngleDeg=*/90,
        /*minPulseUs=*/1000,  // SG90 datasheet: 1000-2000 us
        /*maxPulseUs=*/2000,
        /*moveSettleMs=*/450,
        /*holdMs=*/250,
        /*returnSettleMs=*/450,
        /*maxActiveMs=*/1500,
        /*minGapMs=*/3000,
    },
    // Target::Light — push-and-return wall light switch press on GPIO 25
    {
        /*pin=*/25,
        /*restAngleDeg=*/0,
        /*pressAngleDeg=*/90,
        /*minPulseUs=*/1000,  // SG90 datasheet: 1000-2000 us
        /*maxPulseUs=*/2000,
        /*moveSettleMs=*/450,
        /*holdMs=*/250,
        /*returnSettleMs=*/450,
        /*maxActiveMs=*/1500,
        /*minGapMs=*/3000,
    },
};

struct ServoCommand {
  Target target;
  TriggerSource source;
  char nodeId[NODE_ID_LEN];
};

QueueHandle_t servoQueue = nullptr;
std::atomic<bool> emergencyStopped{false};
std::atomic<bool> channelBusy[2] = {false, false};
std::atomic<uint32_t> lastPressEndedMs[2] = {0, 0};
std::atomic<bool> hasPressedOnce[2] = {false, false};

size_t targetIndex(Target target) {
  return target == Target::Light ? 1 : 0;
}

const ChannelConfig &configFor(Target target) {
  return kDefaultConfigs[targetIndex(target)];
}

uint32_t angleToDuty(const ChannelConfig &cfg, uint8_t angleDeg) {
  const uint8_t clamped = std::min<uint8_t>(angleDeg, 180);
  const uint32_t pulseUs =
      cfg.minPulseUs + (static_cast<uint32_t>(clamped) * (cfg.maxPulseUs - cfg.minPulseUs)) / 180U;
  return (pulseUs * kPwmMaxDuty) / kPwmPeriodUs;
}

void detachPinLow(int8_t pin) {
  if (pin < 0) return;
  const uint8_t gpio = static_cast<uint8_t>(pin);
  ledcWrite(gpio, 0);
  ledcDetach(gpio);
  pinMode(gpio, OUTPUT);
  digitalWrite(gpio, LOW);
}

bool waitWithinBudget(uint32_t desiredMs, uint32_t startedAtMs, uint32_t maxActiveMs) {
  uint32_t waitedMs = 0;
  while (waitedMs < desiredMs) {
    if (emergencyStopped.load(std::memory_order_acquire)) {
      return false;
    }
    const uint32_t elapsedMs = millis() - startedAtMs;
    if (elapsedMs >= maxActiveMs) {
      return false;
    }
    const uint32_t remainingBudgetMs = maxActiveMs - elapsedMs;
    const uint32_t remainingWaitMs = desiredMs - waitedMs;
    const uint32_t sliceMs = std::min({kAbortPollSliceMs, remainingBudgetMs, remainingWaitMs});
    vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(sliceMs)));
    waitedMs += sliceMs;
  }
  return !emergencyStopped.load(std::memory_order_acquire);
}

void executePushAndReturn(const ServoCommand &cmd) {
  const size_t idx = targetIndex(cmd.target);
  const ChannelConfig &cfg = configFor(cmd.target);
  if (cfg.pin < 0 || emergencyStopped.load(std::memory_order_acquire)) {
    channelBusy[idx].store(false, std::memory_order_release);
    return;
  }

  const uint8_t gpio = static_cast<uint8_t>(cfg.pin);
  if (!ledcAttach(gpio, kPwmFreqHz, kPwmResolutionBits)) {
    Serial.printf("Servo %s attach failed on GPIO%u\n", targetToString(cmd.target), gpio);
    channelBusy[idx].store(false, std::memory_order_release);
    return;
  }

  Serial.printf("Servo %s [%s] %s pressing on GPIO%u (%u deg -> %u deg)\n",
                cmd.nodeId,
                sourceToString(cmd.source),
                targetToString(cmd.target),
                gpio,
                cfg.pressAngleDeg,
                cfg.restAngleDeg);

  const uint32_t startedAtMs = millis();
  const auto pulseDuty = [](uint32_t us) { return (us * kPwmMaxDuty) / kPwmPeriodUs; };
  bool pressCompleted;
  if (kContinuousServo) {
    // Spin out, pause with no pulses (= stopped), then spin back the other way.
    ledcWrite(gpio, pulseDuty(kStopPulseUs + kSpinOffsetUs));
    pressCompleted = waitWithinBudget(kSpinOutMs[idx], startedAtMs, cfg.maxActiveMs);
    ledcWrite(gpio, 0);
    pressCompleted = pressCompleted && waitWithinBudget(cfg.holdMs, startedAtMs, cfg.maxActiveMs);
  } else {
    ledcWrite(gpio, angleToDuty(cfg, cfg.pressAngleDeg));
    pressCompleted =
        waitWithinBudget(cfg.moveSettleMs + cfg.holdMs, startedAtMs, cfg.maxActiveMs);
  }

  if (pressCompleted) {
    ledcWrite(gpio, kContinuousServo ? pulseDuty(kStopPulseUs - kSpinOffsetUs)
                                     : angleToDuty(cfg, cfg.restAngleDeg));
    waitWithinBudget(kContinuousServo ? kSpinBackMs[idx] : cfg.returnSettleMs, startedAtMs,
                     cfg.maxActiveMs);
  } else {
    Serial.printf("Servo %s aborted (emergency=%d, elapsed=%lu ms)\n",
                  targetToString(cmd.target),
                  emergencyStopped.load(std::memory_order_acquire) ? 1 : 0,
                  static_cast<unsigned long>(millis() - startedAtMs));
  }

  // Always cut PWM at the end of a cycle (anti-stall / TC-E05).
  detachPinLow(cfg.pin);
  lastPressEndedMs[idx].store(millis(), std::memory_order_release);
  hasPressedOnce[idx].store(true, std::memory_order_release);
  channelBusy[idx].store(false, std::memory_order_release);

  Serial.printf("Servo %s [%s] %s finished (%lu ms, PWM detached)\n",
                cmd.nodeId,
                sourceToString(cmd.source),
                targetToString(cmd.target),
                static_cast<unsigned long>(millis() - startedAtMs));
}

void servoTask(void *) {
  ServoCommand cmd;
  for (;;) {
    if (xQueueReceive(servoQueue, &cmd, portMAX_DELAY) == pdPASS) {
      executePushAndReturn(cmd);
    }
  }
}

}  // namespace

void beginServoActuators() {
  for (const ChannelConfig &cfg : kDefaultConfigs) {
    if (cfg.pin >= 0) {
      const uint8_t gpio = static_cast<uint8_t>(cfg.pin);
      pinMode(gpio, OUTPUT);
      digitalWrite(gpio, LOW);
    }
  }

  if (servoQueue == nullptr) {
    servoQueue = xQueueCreate(kServoQueueDepth, sizeof(ServoCommand));
    if (servoQueue == nullptr ||
        xTaskCreate(servoTask, "Servo", 4096, nullptr, kServoTaskPriority, nullptr) != pdPASS) {
      Serial.println("Servo task initialization failed");
      if (servoQueue != nullptr) {
        vQueueDelete(servoQueue);
        servoQueue = nullptr;
      }
    } else {
      Serial.printf("Servo actuator ready (AC=GPIO%d, Light=GPIO%d)\n",
                    kDefaultConfigs[0].pin, kDefaultConfigs[1].pin);
    }
  }
}

bool isServoConfigured(Target target) {
  return configFor(target).pin >= 0;
}

bool isServoBusy(Target target) {
  const size_t idx = targetIndex(target);
  if (channelBusy[idx].load(std::memory_order_acquire)) {
    return true;
  }
  if (!hasPressedOnce[idx].load(std::memory_order_acquire)) {
    return false;
  }
  const uint32_t elapsed = millis() - lastPressEndedMs[idx].load(std::memory_order_acquire);
  return elapsed < configFor(target).minGapMs;
}

bool triggerServoOff(Target target, TriggerSource source, const char *nodeId) {
  if (!isServoConfigured(target) || servoQueue == nullptr ||
      emergencyStopped.load(std::memory_order_acquire)) {
    return false;
  }

  const size_t idx = targetIndex(target);
  if (isServoBusy(target)) {
    return false;
  }

  bool expected = false;
  if (!channelBusy[idx].compare_exchange_strong(expected, true)) {
    return false;
  }

  ServoCommand cmd = {};
  cmd.target = target;
  cmd.source = source;
  if (nodeId != nullptr) {
    std::strncpy(cmd.nodeId, nodeId, NODE_ID_LEN - 1);
    cmd.nodeId[NODE_ID_LEN - 1] = '\0';
  }

  if (xQueueSend(servoQueue, &cmd, 0) != pdPASS) {
    channelBusy[idx].store(false, std::memory_order_release);
    return false;
  }
  return true;
}

void setServoEmergencyStop(bool stopped) {
  emergencyStopped.store(stopped, std::memory_order_release);
  if (stopped && servoQueue != nullptr) {
    ServoCommand dropped;
    while (xQueueReceive(servoQueue, &dropped, 0) == pdPASS) {
      channelBusy[targetIndex(dropped.target)].store(false, std::memory_order_release);
    }
  }
  Serial.printf("Servo emergency stop %s\n", stopped ? "ENGAGED" : "CLEARED");
}

bool isServoEmergencyStopped() {
  return emergencyStopped.load(std::memory_order_acquire);
}

const char *targetToString(Target target) {
  return target == Target::Light ? "light" : "ac";
}

const char *sourceToString(TriggerSource source) {
  return source == TriggerSource::RemoteCmd ? "REMOTE" : "AUTO";
}

}  // namespace airtomic_servo
