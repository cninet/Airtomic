#include <Arduino.h>

#include "gateway/local_sensors.h"

void setup() {
  Serial.begin(115200);
  beginLocalSensors();
  Serial.println("Gateway sensor test (LDR + PIR + HC-SR04; PIR=-1 during warm-up)");
}

void loop() {
  const LocalReadings readings = readLocalSensors();
  Serial.printf("LDR=%d PIR=%d DIST=%.1f cm\n",
                readings.lightRaw, readings.pir, readings.distCm);
  delay(1000);
}
