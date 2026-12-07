#include "ota_update.h"

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <WiFi.h>
#include <esp_err.h>
#include <esp_ota_ops.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "servo_actuator.h"

#if __has_include("gateway_secrets.h")
#include "gateway_secrets.h"
#endif
#ifndef OTA_PASSWORD
#define OTA_PASSWORD ""
#endif

// Tell the Arduino core NOT to auto-confirm a new OTA image at boot. It stays PENDING_VERIFY
// until otaLoop() confirms it; if it crashes or reboots first, the bootloader (built with
// CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y) boots the previous image instead.
extern "C" bool verifyRollbackLater() { return true; }

namespace {

constexpr char kHostname[] = "airtomic-gw";
// Longer than servo_actuator's 50 ms abort poll slice so servoTask detaches PWM before flash writes.
constexpr uint32_t kServoAbortSettleMs = 60;
constexpr uint32_t kConfirmRetryIntervalMs = 5000;

bool otaStarted = false;
bool verified = false;
OtaWifiTimer wifiTimer;
OtaEstopGuard estopGuard;
bool confirmFailedOnce = false;
uint32_t lastConfirmErrMs = 0;

bool runningImagePendingVerify(const esp_partition_t *running) {
  if (running == nullptr) return false;
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(running, &state) == ESP_OK &&
         state == ESP_OTA_IMG_PENDING_VERIFY;
}

void confirmOrRollBack(uint32_t now, bool wifiUp, uint32_t wifiUpForMs) {
  const bool otaEnabled = OTA_PASSWORD[0] != '\0';
  const OtaVerdict verdict = otaVerdict(wifiUp, wifiUpForMs, now, otaEnabled);
  if (verdict == OtaVerdict::Confirm) {
    if (confirmFailedOnce && now - lastConfirmErrMs < kConfirmRetryIntervalMs) return;
    const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
      verified = true;
      Serial.println("OTA: new firmware confirmed (rollback cancelled)");
    } else {
      confirmFailedOnce = true;
      lastConfirmErrMs = now;
      Serial.printf("OTA: failed to confirm firmware (%s), will retry\n", esp_err_to_name(err));
    }
  } else if (verdict == OtaVerdict::RollBack) {
    Serial.println("OTA: new firmware not healthy after 3 min, rolling back");
    Serial.flush();
    const esp_err_t err = esp_ota_mark_app_invalid_rollback_and_reboot();
    // Only reached if rollback failed (e.g. no valid previous slot); stop looping every 10 ms.
    Serial.printf("OTA: rollback failed (%s), staying on current image\n", esp_err_to_name(err));
    verified = true;
  }
}

void startOta() {
  ArduinoOTA.setHostname(kHostname);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([] {
    // Never let a servo move mid-flash; wait one poll slice so servoTask detaches PWM first.
    estopGuard.onStart(airtomic_servo::isServoEmergencyStopped());
    airtomic_servo::setServoEmergencyStop(true);
    vTaskDelay(pdMS_TO_TICKS(kServoAbortSettleMs));
    Serial.println("OTA: update started, servos stopped");
  });
  ArduinoOTA.onEnd([] {
    estopGuard.onEnd();
    Serial.println("OTA: upload done, rebooting");
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("OTA: failed (error %u), still running the old firmware\n", error);
    bool restoreState = false;
    if (estopGuard.onError(restoreState) &&
        airtomic_servo::isServoEmergencyStopped() != restoreState) {
      airtomic_servo::setServoEmergencyStop(restoreState);
    }
  });
  ArduinoOTA.begin();
  otaStarted = true;
  Serial.printf("OTA ready: %s.local (%s)\n", kHostname, WiFi.localIP().toString().c_str());
}

}  // namespace

void otaLoop(uint32_t now) {
  static bool initialized = false;
  if (!initialized) {
    // Check PENDING_VERIFY once at boot instead of reading otadata from flash every 10 ms.
    // TC-F05 evidence: build time changes after an OTA, and the slot flips app0 <-> app1
    // (or flips back after a rollback).
    initialized = true;
    const esp_partition_t *running = esp_ota_get_running_partition();
    const bool pending = runningImagePendingVerify(running);
    verified = !pending;
    Serial.printf("Firmware built %s %s, running from %s%s\n", __DATE__, __TIME__,
                  running != nullptr ? running->label : "unknown",
                  pending ? " (new OTA image, waiting for health check)" : "");
  }

  const bool wifiUp = WiFi.status() == WL_CONNECTED;
  const uint32_t wifiUpForMs = wifiTimer.update(wifiUp, now);

  if (!verified) {
    confirmOrRollBack(now, wifiUp, wifiUpForMs);
    if (!verified) return;  // Keep the fallback partition intact until this image is confirmed.
  }

  if (OTA_PASSWORD[0] == '\0') return;  // no password set -> OTA stays off
  if (!otaStarted && wifiUp) startOta();
  if (otaStarted) ArduinoOTA.handle();
}
