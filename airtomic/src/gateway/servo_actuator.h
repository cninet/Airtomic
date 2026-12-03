#pragma once

#include <cstdint>

namespace airtomic_servo {

enum class Target : uint8_t {
  Ac = 0,
  Light = 1,
};

enum class TriggerSource : uint8_t {
  AiAutoOff = 0,
  RemoteCmd = 1,
};

struct ChannelConfig {
  int8_t pin = -1;                // -1 = disabled / no physical servo wired
  uint8_t restAngleDeg = 0;       // Resting angle when idle
  uint8_t pressAngleDeg = 90;     // Actuation angle to press button/switch
  uint16_t minPulseUs = 500;      // Pulse width at 0 deg
  uint16_t maxPulseUs = 2400;     // Pulse width at 180 deg
  uint32_t moveSettleMs = 450;    // Time for arm to travel to pressAngleDeg
  uint32_t holdMs = 250;          // Dwell time while pressing
  uint32_t returnSettleMs = 450;  // Time to return to restAngleDeg
  uint32_t maxActiveMs = 1500;    // Hard anti-stall timeout before PWM detach
  uint32_t minGapMs = 3000;       // Minimum cooldown between presses on same channel
};

// Initializes the non-blocking FreeRTOS servo worker task and queue.
void beginServoActuators();

// Returns true if the target channel has a valid GPIO pin configured (>= 0).
bool isServoConfigured(Target target);

// Returns true if the target channel is currently executing or cooling down from a press.
bool isServoBusy(Target target);

// Queues a push-and-return OFF press for the given target (non-blocking).
// Returns false if unconfigured, emergency-stopped, busy/in cooldown, or queue full.
bool triggerServoOff(Target target, TriggerSource source, const char *nodeId);

// Safety override: blocks further actuation and aborts any active press cycle.
void setServoEmergencyStop(bool stopped);
bool isServoEmergencyStopped();

const char *targetToString(Target target);
const char *sourceToString(TriggerSource source);

}  // namespace airtomic_servo
