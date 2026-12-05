#include "local_sensors.h"

#include <Arduino.h>
#include <esp_timer.h>

namespace {

constexpr uint8_t kLdrPin = 34;  // ADC1 works while Wi-Fi is active.
constexpr uint8_t kPirPin = 32;
constexpr uint8_t kTrigPin = 27;  // HC-SR04 TRIG (mounted beside doorway)
constexpr uint8_t kEchoPin = 33;  // HC-SR04 ECHO (via 2.2k/3.3k divider to 3.3V)
constexpr uint32_t kEchoTimeoutUs = 30000;
constexpr uint32_t kDoorPollIntervalMs = 150;
constexpr uint8_t kDoorInvalidResetCount = 3;
constexpr int64_t kPirWarmupUs = 60LL * 1000 * 1000;

int64_t pirReadyAtUs;
portMUX_TYPE pirMux = portMUX_INITIALIZER_UNLOCKED;
bool pirMotionLatched = false;

bool doorPollerActive = false;
uint32_t lastDoorPollMs = 0;
float doorRecent[3] = {};
uint8_t doorRecentCount = 0;
uint8_t doorRecentIdx = 0;
uint8_t doorInvalidStreak = 0;
bool hasLatchedDoorMin = false;
float latchedDoorMinCm = -1.0f;

float medianOf3(float a, float b, float c) {
  const float lo = a < b ? (a < c ? a : c) : (b < c ? b : c);
  const float hi = a > b ? (a > c ? a : c) : (b > c ? b : c);
  return (a + b + c) - lo - hi;
}

void IRAM_ATTR onPirRising() {
  if (esp_timer_get_time() >= pirReadyAtUs) {
    portENTER_CRITICAL_ISR(&pirMux);
    pirMotionLatched = true;
    portEXIT_CRITICAL_ISR(&pirMux);
  }
}

float readDistanceCm() {
  digitalWrite(kTrigPin, LOW);
  delayMicroseconds(2);
  digitalWrite(kTrigPin, HIGH);
  delayMicroseconds(10);
  digitalWrite(kTrigPin, LOW);

  const unsigned long echoUs = pulseIn(kEchoPin, HIGH, kEchoTimeoutUs);
  const float distanceCm = echoUs / 58.0f;
  return distanceCm >= 2.0f && distanceCm <= 400.0f ? distanceCm : -1.0f;
}

float takeDoorDistanceCm() {
  if (!doorPollerActive) {
    return readDistanceCm();
  }
  if (hasLatchedDoorMin) {
    const float result = latchedDoorMinCm;
    hasLatchedDoorMin = false;
    latchedDoorMinCm = -1.0f;
    return result;
  }
  if (doorRecentCount > 0) {
    const uint8_t latestIdx = (doorRecentIdx + 2) % 3;
    return doorRecent[latestIdx];
  }
  return -1.0f;
}

}  // namespace

void beginLocalSensors() {
  pinMode(kLdrPin, INPUT);
  analogReadResolution(12);
  analogSetPinAttenuation(kLdrPin, ADC_11db);

  pinMode(kPirPin, INPUT);
  pirReadyAtUs = esp_timer_get_time() + kPirWarmupUs;
  attachInterrupt(kPirPin, onPirRising, RISING);

  pinMode(kTrigPin, OUTPUT);
  digitalWrite(kTrigPin, LOW);
  pinMode(kEchoPin, INPUT);

  doorPollerActive = false;
  lastDoorPollMs = 0;
  doorRecentCount = 0;
  doorRecentIdx = 0;
  doorInvalidStreak = 0;
  hasLatchedDoorMin = false;
  latchedDoorMinCm = -1.0f;
}

void pollDoorDistance() {
  const uint32_t now = millis();
  if (doorPollerActive && now - lastDoorPollMs < kDoorPollIntervalMs) {
    return;
  }
  doorPollerActive = true;
  lastDoorPollMs = now;

  const float sample = readDistanceCm();
  if (sample < 0.0f) {
    if (doorInvalidStreak < kDoorInvalidResetCount) {
      ++doorInvalidStreak;
      if (doorInvalidStreak >= kDoorInvalidResetCount) {
        doorRecentCount = 0;
        doorRecentIdx = 0;
      }
    }
    return;
  }

  doorInvalidStreak = 0;
  doorRecent[doorRecentIdx] = sample;
  doorRecentIdx = (doorRecentIdx + 1) % 3;
  if (doorRecentCount < 3) {
    ++doorRecentCount;
  }

  if (doorRecentCount == 3) {
    const float filtered = medianOf3(doorRecent[0], doorRecent[1], doorRecent[2]);
    if (!hasLatchedDoorMin || filtered < latchedDoorMinCm) {
      latchedDoorMinCm = filtered;
      hasLatchedDoorMin = true;
    }
  }
}

LocalReadings readLocalSensors(bool includeDistance) {
  const float distCm = includeDistance ? takeDoorDistanceCm() : -1.0f;
  // Active-low 3-pin LDR module (dark -> 4095, bright -> lower ADC); invert to brightness 0..4095.
  const int rawAdc = analogRead(kLdrPin);
  const int lightRaw = (rawAdc >= 4095) ? 0 : ((rawAdc <= 0) ? 4095 : (4095 - rawAdc));
  LocalReadings readings{lightRaw, -1, distCm};
  if (esp_timer_get_time() < pirReadyAtUs) {
    return readings;
  }

  portENTER_CRITICAL(&pirMux);
  const bool detected = pirMotionLatched;
  pirMotionLatched = false;
  portEXIT_CRITICAL(&pirMux);

  readings.pir = (detected || digitalRead(kPirPin) == HIGH) ? 1 : 0;
  return readings;
}
