#pragma once

struct LocalReadings {
  int lightRaw;  // ESP32 ADC reading, 0 to 4095.
  int pir;       // -1 during warm-up, 0 idle, 1 motion.
  float distCm;  // HC-SR04 doorway distance in cm, -1 if no echo.
};

void beginLocalSensors();
// Polls HC-SR04 at a fixed cadence (~150 ms), rejects single-sample spikes via
// a 3-sample median, and latches the shortest doorway distance until consumed.
void pollDoorDistance();
LocalReadings readLocalSensors(bool includeDistance = true);
