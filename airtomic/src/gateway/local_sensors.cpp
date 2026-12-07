#include "local_sensors.h"

#include <Arduino.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>

namespace {

constexpr uint8_t kLdrPin = 34;  // ADC1 works while Wi-Fi is active.
constexpr uint8_t kPirPin = 32;
constexpr uint8_t kTrigPin = 27;  // HC-SR04 TRIG (mounted beside doorway)
constexpr uint8_t kEchoPin = 33;  // HC-SR04 ECHO (via 2.2k/3.3k divider to 3.3V)
// 20 ms echo timeout = 20000 / 58 ~ 344 cm max range (wider than any doorway) and caps
// how long pulseIn() can block the low-priority loop task (was 30 ms).
constexpr uint32_t kEchoTimeoutUs = 20000;
constexpr uint32_t kDoorPollIntervalMs = 150;
constexpr uint8_t kDoorInvalidResetCount = 3;
// One analogRead can be off by hundreds of counts (Wi-Fi TX / servo current dips the
// rail) and LED room lights ripple at 100 Hz. Sample across ~2 ripple periods and
// average the middle half so one spike cannot flip the AI's light state.
constexpr int kLdrSamples = 16;
constexpr uint32_t kLdrSampleGapUs = 1250;
constexpr int64_t kPirWarmupUs = 60LL * 1000 * 1000;

int64_t pirReadyAtUs;
// ---- PIR: interrupt + deferred processing (E2) ----
// ISR only wakes pirEventTask; all real work (timestamp, level, latch, log) runs in task context.
constexpr UBaseType_t kPirTaskPriority = 3;  // same tier as AI control: motion must be latched promptly
constexpr uint32_t kPirLogMinGapMs = 2000;   // rate-limit Serial log so a busy room cannot spam it
portMUX_TYPE pirMux = portMUX_INITIALIZER_UNLOCKED;  // guards the three PIR fields below
bool pirLevelHigh = false;                 // PIR output is HIGH right now (motion still in progress)
bool pirTriggeredSinceLastPacket = false;  // a rising edge happened since the last readLocalSensors()
int64_t lastPirTriggerUs = 0;              // esp_timer time of the latest rising edge
TaskHandle_t pirTaskHandle = nullptr;

// Door latch is written by pollDoorDistance() (loop task) and consumed by readLocalSensors()
// (aiControlTask), so every access to the fields below goes through doorMux.
portMUX_TYPE doorMux = portMUX_INITIALIZER_UNLOCKED;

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

// Top half: runs on every PIR edge. Only a warm-up check and a task notification; no
// Serial, no locks, no GPIO reads. portYIELD_FROM_ISR switches straight to pirEventTask
// if it outranks the interrupted task, so the edge is handled within microseconds.
void IRAM_ATTR onPirEdgeIsr() {
  if (esp_timer_get_time() < pirReadyAtUs || pirTaskHandle == nullptr) return;
  BaseType_t higherPriorityWoken = pdFALSE;
  vTaskNotifyGiveFromISR(pirTaskHandle, &higherPriorityWoken);
  portYIELD_FROM_ISR(higherPriorityWoken);
}

// Bottom half: blocks (0% CPU) until the ISR notifies it, then records the event.
void pirEventTask(void *) {
  // Before warm-up the ISR drops edges, so take one reading of the level the moment
  // warm-up ends; after that the level is only updated from edge events.
  const int64_t waitUs = pirReadyAtUs - esp_timer_get_time();
  if (waitUs > 0) vTaskDelay(pdMS_TO_TICKS(waitUs / 1000) + 1);
  const bool initialHigh = digitalRead(kPirPin) == HIGH;
  portENTER_CRITICAL(&pirMux);
  pirLevelHigh = initialHigh;
  pirTriggeredSinceLastPacket = pirTriggeredSinceLastPacket || initialHigh;
  portEXIT_CRITICAL(&pirMux);

  uint32_t lastLogMs = 0;
  bool loggedOnce = false;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);  // sleep until the next PIR edge
    const int64_t nowUs = esp_timer_get_time();
    const bool high = digitalRead(kPirPin) == HIGH;  // edge direction, read once per event
    bool rising;
    portENTER_CRITICAL(&pirMux);
    rising = high && !pirLevelHigh;
    pirLevelHigh = high;
    if (rising) {
      lastPirTriggerUs = nowUs;
      pirTriggeredSinceLastPacket = true;
    }
    portEXIT_CRITICAL(&pirMux);

    const uint32_t nowMs = millis();
    if (rising && (!loggedOnce || nowMs - lastLogMs >= kPirLogMinGapMs)) {
      loggedOnce = true;
      lastLogMs = nowMs;
      Serial.printf("PIR motion (IRQ) at t=%.3f s\n", nowUs / 1e6);
    }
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
  float result = -1.0f;
  portENTER_CRITICAL(&doorMux);
  if (hasLatchedDoorMin) {
    result = latchedDoorMinCm;
    hasLatchedDoorMin = false;
    latchedDoorMinCm = -1.0f;
  } else if (doorRecentCount > 0) {
    result = doorRecent[(doorRecentIdx + 2) % 3];
  }
  portEXIT_CRITICAL(&doorMux);
  return result;
}

}  // namespace

void beginLocalSensors() {
  pinMode(kLdrPin, INPUT);
  analogReadResolution(12);
  analogSetPinAttenuation(kLdrPin, ADC_11db);

  pinMode(kPirPin, INPUT);
  pirReadyAtUs = esp_timer_get_time() + kPirWarmupUs;
  if (pirTaskHandle == nullptr &&
      xTaskCreate(pirEventTask, "PirEvent", 3072, nullptr, kPirTaskPriority, &pirTaskHandle) != pdPASS) {
    pirTaskHandle = nullptr;
    Serial.println("PIR event task creation failed");
  }
  // CHANGE (not RISING) so the task also sees the falling edge and knows when motion ends.
  attachInterrupt(kPirPin, onPirEdgeIsr, CHANGE);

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

  // pulseIn() runs outside the lock; only the short state update below is guarded.
  const float sample = readDistanceCm();
  portENTER_CRITICAL(&doorMux);
  if (sample < 0.0f) {
    if (doorInvalidStreak < kDoorInvalidResetCount) {
      ++doorInvalidStreak;
      if (doorInvalidStreak >= kDoorInvalidResetCount) {
        doorRecentCount = 0;
        doorRecentIdx = 0;
      }
    }
    portEXIT_CRITICAL(&doorMux);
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
  portEXIT_CRITICAL(&doorMux);
}

static int readLdrFiltered() {
  int samples[kLdrSamples];
  for (int i = 0; i < kLdrSamples; ++i) {
    samples[i] = analogRead(kLdrPin);
    delayMicroseconds(kLdrSampleGapUs);
  }
  std::sort(samples, samples + kLdrSamples);
  long sum = 0;
  for (int i = kLdrSamples / 4; i < kLdrSamples * 3 / 4; ++i) sum += samples[i];
  return static_cast<int>(sum / (kLdrSamples / 2));
}

LocalReadings readLocalSensors(bool includeDistance) {
  const float distCm = includeDistance ? takeDoorDistanceCm() : -1.0f;
  // Active-low 3-pin LDR module (dark -> 4095, bright -> lower ADC); invert to brightness 0..4095.
  const int rawAdc = readLdrFiltered();
  const int lightRaw = (rawAdc >= 4095) ? 0 : ((rawAdc <= 0) ? 4095 : (4095 - rawAdc));
  LocalReadings readings{lightRaw, -1, distCm};
  if (esp_timer_get_time() < pirReadyAtUs) {
    return readings;
  }

  // No GPIO polling here: just consume what the ISR + pirEventTask recorded.
  // pir=1 if motion started since the last packet OR the PIR output is still HIGH.
  portENTER_CRITICAL(&pirMux);
  const bool detected = pirTriggeredSinceLastPacket || pirLevelHigh;
  pirTriggeredSinceLastPacket = false;
  portEXIT_CRITICAL(&pirMux);

  readings.pir = detected ? 1 : 0;
  return readings;
}
