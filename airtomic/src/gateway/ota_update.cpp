#include "ota_update.h"

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <WiFi.h>
#include <esp_ota_ops.h>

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

bool otaStarted = false;
bool verified = false;
uint32_t wifiUpSinceMs = 0;
bool estopBeforeOta = false;

bool runningImagePendingVerify() {
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
         state == ESP_OTA_IMG_PENDING_VERIFY;
}

void confirmOrRollBack(uint32_t now, bool wifiUp) {
  if (!runningImagePendingVerify()) {
    verified = true;  // flashed over USB, or already confirmed: nothing to do
    return;
  }
  const OtaVerdict verdict = otaVerdict(wifiUp, wifiUp ? now - wifiUpSinceMs : 0, now);
  if (verdict == OtaVerdict::Confirm) {
    esp_ota_mark_app_valid_cancel_rollback();
    verified = true;
    Serial.println("OTA: new firmware confirmed (rollback cancelled)");
  } else if (verdict == OtaVerdict::RollBack) {
    Serial.println("OTA: new firmware not healthy after 3 min, rolling back");
    Serial.flush();
    esp_ota_mark_app_invalid_rollback_and_reboot();
  }
}

void startOta() {
  ArduinoOTA.setHostname(kHostname);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([] {
    // Never let a servo move mid-flash.
    estopBeforeOta = airtomic_servo::isServoEmergencyStopped();
    airtomic_servo::setServoEmergencyStop(true);
    Serial.println("OTA: update started, servos stopped");
  });
  ArduinoOTA.onEnd([] { Serial.println("OTA: upload done, rebooting"); });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("OTA: failed (error %u), still running the old firmware\n", error);
    airtomic_servo::setServoEmergencyStop(estopBeforeOta);
  });
  ArduinoOTA.begin();
  otaStarted = true;
  Serial.printf("OTA ready: %s.local (%s)\n", kHostname, WiFi.localIP().toString().c_str());
}

}  // namespace

void otaLoop(uint32_t now) {
  static bool bannerShown = false;
  if (!bannerShown) {
    // TC-F05 evidence: build time changes after an OTA, and the slot flips ota_0 <-> ota_1
    // (or flips back after a rollback).
    bannerShown = true;
    Serial.printf("Firmware built %s %s, running from %s%s\n", __DATE__, __TIME__,
                  esp_ota_get_running_partition()->label,
                  runningImagePendingVerify() ? " (new OTA image, waiting for health check)" : "");
  }

  const bool wifiUp = WiFi.status() == WL_CONNECTED;
  if (!wifiUp) {
    wifiUpSinceMs = 0;
  } else if (wifiUpSinceMs == 0) {
    wifiUpSinceMs = now == 0 ? 1 : now;
  }

  if (!verified) confirmOrRollBack(now, wifiUp);

  if (OTA_PASSWORD[0] == '\0') return;  // no password set -> OTA stays off
  if (!otaStarted && wifiUp) startOta();
  if (otaStarted) ArduinoOTA.handle();
}
