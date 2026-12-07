#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/queue.h>

#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <ctime>
#include <sys/time.h>

#include "AirtomicRuleAI.h"
#include "discord_notify.h"
#include "firebase_cloud.h"
#include "local_sensors.h"
#include "messages.h"
#include "ota_update.h"
#include "servo_actuator.h"

namespace {
constexpr size_t kRecentCount = 16;
constexpr uint32_t kDuplicateWindowMs = ACK_TIMEOUT_MS * (MAX_RETRIES + 1) + 300;
// Store-and-forward buffer while Wi-Fi/Firebase is down: SN01 sends every NODE_PERIOD_MS (5 s),
// so 64 slots = 320 s (> 5 min) of readings. Lives on the heap (64 x 84 B PendingUpload = ~5.4 KB).
constexpr size_t kCloudQueueDepth = 64;
constexpr size_t kRemoteCmdQueueDepth = 4;
constexpr size_t kMaxAiNodes = 8;
// Physical servo on this gateway acts only for this node_id (prevents simulated nodes SN02/SN03 from moving it).
constexpr char kActuatorNodeId[] = "SN01";
// Poll /cmd/<kActuatorNodeId> at <= 1.5s cadence (meets TC-N06 <= 2s requirement).
constexpr uint32_t kCmdPollIntervalMs = 1500;
// Keep false for normal use (ABSENT confirmed after 3 minutes).
// Flip to true ONLY when recording the demo clip / Live Demo: ABSENT is then confirmed in 30 s.
constexpr bool kUseDemoFastAi = false;
// ---- FreeRTOS task priorities (E1). Higher number = runs first. ----
// 4 servoTask    (servo_actuator.cpp) safety-critical actuator, cuts PWM on timeout / E-Stop.
// 3 aiControlTask real-time control loop: radio packet -> local sensors -> ML -> servo/cloud/alerts.
//   (pirEventTask in local_sensors.cpp also runs at 3: deferred half of the PIR interrupt.)
// 2 uploadTask   Firebase store-and-forward + /cmd polling; slow HTTPS, must not delay control.
// 1 discordTask  best-effort notifications; anything above may preempt it.
// 1 loopTask     (Arduino loop) Wi-Fi watchdog, LED, E-Stop button/Serial, HC-SR04 polling.
// All tasks block on queues / vTaskDelay, so lower priorities still get CPU time.
constexpr UBaseType_t kAiControlTaskPriority = 3;
constexpr UBaseType_t kUploadTaskPriority = 2;
constexpr UBaseType_t kDiscordTaskPriority = 1;
constexpr uint32_t kAiControlStackBytes = 8192;  // AlertMsg (640 B) + vsnprintf + float printf
// Wake aiControlTask at least this often (no packet) to apply remote-cmd events and summaries.
constexpr uint32_t kAiIdleWakeMs = 100;
// ---- Manual Emergency Stop (M7 / TC-E03) ----
constexpr uint8_t kEStopButtonPin = 0;  // on-board BOOT button, active LOW
constexpr uint32_t kEStopDebounceMs = 50;
// ---- Discord notifications ----
constexpr size_t kAlertQueueDepth = 16;
constexpr int kDiscordMaxAttempts = 3;
// Minimum gap between two wasting / door alerts for the same node.
constexpr uint32_t kAlertCooldownMs = 10UL * 60 * 1000;
// Occupancy (enter / leave) messages: at most one per node per this gap. A
// change inside the gap is reported once the gap passes, if it still holds.
constexpr uint32_t kOccupancyMinGapMs = 60UL * 1000;
// Temperature / humidity alerts with hysteresis so values hovering near the
// threshold do not spam the channel.
constexpr float kTempHighC = 30.0f;
constexpr float kTempClearC = 29.0f;
constexpr float kHumHighPct = 80.0f;
constexpr float kHumClearPct = 75.0f;
// Periodic per-node summary (counted from boot, not aligned to the clock).
constexpr uint32_t kSummaryIntervalMs = 60UL * 60 * 1000;
// Wi-Fi drops shorter than this do not produce a "back online" message.
constexpr uint32_t kMinOfflineReportMs = 30UL * 1000;
// Gaps between packets longer than this are not counted in summary durations.
constexpr uint32_t kMaxStatGapMs = 60UL * 1000;
// Standalone operation: onboard LED status & periodic Wi-Fi reconnect watchdog.
constexpr uint8_t kStatusLedPin = 2;
constexpr uint32_t kWifiBlinkMs = 250;
constexpr uint32_t kPacketWinkMs = 100;
constexpr uint32_t kWifiRetryIntervalMs = 20000;

enum AlertKind : uint8_t {
  kAlertWasting = 0,
  kAlertDoorOpen = 1,
  kAlertAutoOffSkipped = 2,  // AI wanted to turn off but no servo could press
  kAlertKindCount
};
// AC / light ON<->OFF messages: at most one per device per node per this gap, so a
// flickering vibration or LDR reading does not spam. A change inside the gap is
// reported once the gap passes, if it still holds.
constexpr uint32_t kDeviceMinGapMs = 60UL * 1000;
// A new AC/light state must hold this long before it is reported, so a flickering
// LDR or vibration reading that flips back and forth never reaches Discord.
constexpr uint32_t kDeviceStableMs = 30UL * 1000;

struct AlertMsg {
  char text[640];      // Thai UTF-8 is 3 bytes per character
  time_t eventTime;    // wall clock when queued (0 until NTP has synced)
  uint32_t queuedMs;   // millis() when queued, to measure send delay
};

// Anything earlier means NTP has not synced yet and time() is still near 1970.
constexpr time_t kMinValidEpoch = 1704067200;  // 2024-01-01 UTC
// Only mention the delay when it is long enough to matter (retries, Wi-Fi down).
constexpr uint32_t kReportDelayMs = 10UL * 1000;
constexpr time_t kThaiUtcOffsetSec = 7 * 3600;

struct SummaryStats {
  uint32_t samples = 0;
  uint32_t tempCount = 0;
  float tempSum = 0.0f;
  float tempMin = 0.0f;
  float tempMax = 0.0f;
  uint32_t humCount = 0;
  float humSum = 0.0f;
  uint32_t occupiedMs = 0;
  uint32_t wastingMs = 0;
};

struct ReceivedPacket {
  NodeMsg reading;
  uint8_t mac[ESP_NOW_ETH_ALEN];
};

struct PendingUpload {
  NodeMsg reading;
  LocalReadings local;
  AiTelemetry ai;
  char historyId[26];
  int64_t rxEpochMs;  // wall-clock time the packet was handled, 0 before NTP sync
};

struct RemoteCmdEvent {
  char nodeId[NODE_ID_LEN];
  bool ac;
  bool light;
};

struct RemoteTargetState {
  airtomic_servo::Target target;
  bool pendingClear = false;
};

struct RecentPacket {
  ReceivedPacket packet;
  uint32_t acceptedAt;
};

struct NodeAiSlot {
  char nodeId[NODE_ID_LEN] = {};
  airtomic_ai::AirtomicRuleEngine engine{
      kUseDemoFastAi ? airtomic_ai::RuleAIConfig::demoFast()
                     : airtomic_ai::RuleAIConfig::roomDefault()};
  bool used = false;
  bool doorWasOpen = false;
  bool alerted[kAlertKindCount] = {};
  uint32_t lastAlertMs[kAlertKindCount] = {};
  bool occupancyKnown = false;
  bool reportedOccupied = false;
  bool occupancyAlerted = false;
  uint32_t lastOccupancyAlertMs = 0;
  bool tempHigh = false;
  bool humHigh = false;
  bool hasLastPacket = false;
  uint32_t lastPacketMs = 0;
  SummaryStats stats;
  // Last AC / light state reported to Discord ([0] = AC, [1] = light).
  bool deviceKnown = false;
  bool reportedOn[2] = {};
  bool deviceAlerted[2] = {};
  uint32_t lastDeviceAlertMs[2] = {};
  uint32_t changeSeenMs[2] = {};  // when the unreported state was first seen; 0 = none
};

QueueHandle_t radioQueue = nullptr;
QueueHandle_t cloudQueue = nullptr;
QueueHandle_t alertQueue = nullptr;
QueueHandle_t remoteCmdQueue = nullptr;
RecentPacket recent[kRecentCount] = {};
size_t recentIndex = 0;
NodeAiSlot aiSlots[kMaxAiNodes];
bool cloudTaskStarted = false;
uint32_t bootIdHigh = 0;
uint32_t bootIdLow = 0;
uint32_t uploadSequence = 0;
// Written by aiControlTask, read by loop for the LED; volatile so loop sees fresh values
// (a torn read only shortens one 100 ms LED wink, so no lock needed).
volatile uint32_t lastPacketLedWinkMs = 0;
volatile bool hasPacketLedWink = false;

void updateStatusLed(uint32_t now) {
  if (WiFi.status() == WL_CONNECTED) {
    const bool winking = hasPacketLedWink && (now - lastPacketLedWinkMs < kPacketWinkMs);
    digitalWrite(kStatusLedPin, winking ? LOW : HIGH);
    return;
  }
  digitalWrite(kStatusLedPin, ((now / kWifiBlinkMs) % 2 == 0) ? HIGH : LOW);
}

void maintainWifi(uint32_t now) {
  if (cloudWifiSsid()[0] == '\0') return;
  static uint32_t lastRetryMs = 0;
  if (WiFi.status() == WL_CONNECTED) {
    lastRetryMs = now;
    return;
  }
  if (now - lastRetryMs >= kWifiRetryIntervalMs) {
    lastRetryMs = now;
    Serial.println("Gateway retrying Wi-Fi connection...");
    WiFi.disconnect(false, false);
    WiFi.begin(cloudWifiSsid(), cloudWifiPassword());
  }
}

NodeAiSlot *getSlotForNode(const char *nodeId) {
  for (auto &slot : aiSlots) {
    if (slot.used && std::strncmp(slot.nodeId, nodeId, NODE_ID_LEN) == 0) {
      return &slot;
    }
  }
  for (auto &slot : aiSlots) {
    if (!slot.used) {
      slot.used = true;
      std::strncpy(slot.nodeId, nodeId, NODE_ID_LEN - 1);
      slot.nodeId[NODE_ID_LEN - 1] = '\0';
      slot.engine.reset();
      return &slot;
    }
  }
  return nullptr;
}

// Queues a printf-style Discord message. Non-blocking: the HTTPS request
// happens in discordTask. Returns false when Discord is off or the queue is full.
bool queueDiscord(const char *format, ...) __attribute__((format(printf, 1, 2)));
bool queueDiscord(const char *format, ...) {
  if (alertQueue == nullptr) return false;
  AlertMsg msg = {};
  va_list args;
  va_start(args, format);
  vsnprintf(msg.text, sizeof(msg.text), format, args);
  va_end(args);
  const time_t now = time(nullptr);
  msg.eventTime = now >= kMinValidEpoch ? now : 0;
  msg.queuedMs = millis();
  if (xQueueSend(alertQueue, &msg, 0) != pdPASS) {
    Serial.println("Discord queue full; message dropped");
    return false;
  }
  return true;
}

bool cooldownPassed(const NodeAiSlot &slot, AlertKind kind, uint32_t now) {
  return !slot.alerted[kind] || now - slot.lastAlertMs[kind] >= kAlertCooldownMs;
}

void markAlerted(NodeAiSlot &slot, AlertKind kind, uint32_t now) {
  slot.alerted[kind] = true;
  slot.lastAlertMs[kind] = now;
}

const char *targetThai(airtomic_servo::Target target) {
  return target == airtomic_servo::Target::Ac ? "แอร์" : "ไฟ";
}

// Reports AC / light turning ON or OFF, however it happened (by hand, servo, ...).
// The first decision after boot only sets the baseline.
void notifyDeviceChanges(NodeAiSlot &slot, const airtomic_ai::RoomDecision &decision, uint32_t now) {
  const bool on[2] = {decision.acOn, decision.lightOn};
  if (!slot.deviceKnown) {
    slot.deviceKnown = true;
    slot.reportedOn[0] = on[0];
    slot.reportedOn[1] = on[1];
    return;
  }
  for (int i = 0; i < 2; ++i) {
    if (on[i] == slot.reportedOn[i]) {
      slot.changeSeenMs[i] = 0;  // flipped back before it settled: drop it
      continue;
    }
    if (slot.changeSeenMs[i] == 0) slot.changeSeenMs[i] = now | 1;  // never store 0
    if (now - slot.changeSeenMs[i] < kDeviceStableMs) continue;
    if (slot.deviceAlerted[i] && now - slot.lastDeviceAlertMs[i] < kDeviceMinGapMs) continue;
    const char *name = i == 0 ? "แอร์" : "ไฟ";
    const char *how = i == 0 ? "ยืนยันจากแรงสั่น" : "ยืนยันจากเซนเซอร์แสง";
    const bool sent = on[i]
        ? queueDiscord("🔌 **[%s] %s ON**\n%s", slot.nodeId, name, how)
        : queueDiscord("✅ **[%s] %s OFF**\n%s", slot.nodeId, name, how);
    if (sent) {
      slot.reportedOn[i] = on[i];
      slot.deviceAlerted[i] = true;
      slot.lastDeviceAlertMs[i] = now;
      slot.changeSeenMs[i] = 0;
    }
  }
}

void notifyAiEvents(NodeAiSlot &slot, const airtomic_ai::RoomDecision &decision, uint32_t now) {
  // shouldAlert fires only once per absence.
  if (decision.shouldAlert && cooldownPassed(slot, kAlertWasting, now) &&
      queueDiscord("⚠️ **[%s] ไม่มีคนอยู่ แต่แอร์/ไฟยัง ON**\n"
                   "แอร์: %s · ไฟ: %s",
                   slot.nodeId, decision.acOn ? "ON" : "OFF",
                   decision.lightOn ? "ON" : "OFF")) {
    markAlerted(slot, kAlertWasting, now);
  }

  // doorOpenTooLong stays true while the door is open: alert on the rising edge.
  // Only latch once the alert is queued, so a full queue or cooldown retries on the next packet.
  if (!decision.doorOpenTooLong) {
    slot.doorWasOpen = false;
  } else if (!slot.doorWasOpen && cooldownPassed(slot, kAlertDoorOpen, now) &&
             queueDiscord("🚪 **[%s] ประตูเปิดค้างนานเกินไป**\nระยะปกติ %.0f cm",
                          slot.nodeId, decision.doorBaselineCm)) {
    markAlerted(slot, kAlertDoorOpen, now);
    slot.doorWasOpen = true;
  }

  // Enter / leave. The first decision after boot only sets the baseline.
  const bool occupied = decision.state != airtomic_ai::RoomState::ABSENT;
  if (!slot.occupancyKnown) {
    slot.occupancyKnown = true;
    slot.reportedOccupied = occupied;
  } else if (occupied != slot.reportedOccupied &&
             (!slot.occupancyAlerted || now - slot.lastOccupancyAlertMs >= kOccupancyMinGapMs)) {
    const bool sent = occupied
        ? queueDiscord("🟢 **[%s] มีคนเข้าห้อง**\nสถานะ: %s", slot.nodeId,
                       decision.state == airtomic_ai::RoomState::SLEEPING ? "กำลังนอน" : "ตื่นอยู่")
        : queueDiscord("⚪ **[%s] ห้องว่างแล้ว**%s", slot.nodeId,
                       decision.acOn || decision.lightOn ? "\nแอร์/ไฟยัง ON" : "");
    if (sent) {
      slot.reportedOccupied = occupied;
      slot.occupancyAlerted = true;
      slot.lastOccupancyAlertMs = now;
    }
  }
}

void notifyClimate(NodeAiSlot &slot, const NodeMsg &reading) {
  if (std::isfinite(reading.temp)) {
    if (!slot.tempHigh && reading.temp >= kTempHighC) {
      if (queueDiscord("🌡️ **[%s] อุณหภูมิสูง %.1f°C**\nเกณฑ์ %.0f°C",
                       slot.nodeId, reading.temp, kTempHighC)) {
        slot.tempHigh = true;
      }
    } else if (slot.tempHigh && reading.temp <= kTempClearC) {
      if (queueDiscord("✅ **[%s] อุณหภูมิกลับมาปกติ**\n%.1f°C", slot.nodeId, reading.temp)) {
        slot.tempHigh = false;
      }
    }
  }
  if (std::isfinite(reading.hum)) {
    if (!slot.humHigh && reading.hum >= kHumHighPct) {
      if (queueDiscord("💧 **[%s] ความชื้นสูง %.0f%%**\nเกณฑ์ %.0f%%",
                       slot.nodeId, reading.hum, kHumHighPct)) {
        slot.humHigh = true;
      }
    } else if (slot.humHigh && reading.hum <= kHumClearPct) {
      if (queueDiscord("✅ **[%s] ความชื้นกลับมาปกติ**\n%.0f%%", slot.nodeId, reading.hum)) {
        slot.humHigh = false;
      }
    }
  }
}

void accumulateStats(NodeAiSlot &slot, const NodeMsg &reading,
                     const airtomic_ai::RoomDecision &decision, uint32_t now) {
  SummaryStats &s = slot.stats;
  ++s.samples;
  if (std::isfinite(reading.temp)) {
    if (s.tempCount == 0 || reading.temp < s.tempMin) s.tempMin = reading.temp;
    if (s.tempCount == 0 || reading.temp > s.tempMax) s.tempMax = reading.temp;
    s.tempSum += reading.temp;
    ++s.tempCount;
  }
  if (std::isfinite(reading.hum)) {
    s.humSum += reading.hum;
    ++s.humCount;
  }
  if (slot.hasLastPacket) {
    const uint32_t dt = now - slot.lastPacketMs;
    if (dt <= kMaxStatGapMs) {
      if (decision.state != airtomic_ai::RoomState::ABSENT) s.occupiedMs += dt;
      if (decision.wastingEnergy) s.wastingMs += dt;
    }
  }
  slot.hasLastPacket = true;
  slot.lastPacketMs = now;
}

void sendSummaries() {
  const unsigned periodMin = kSummaryIntervalMs / 60000UL;
  for (auto &slot : aiSlots) {
    if (!slot.used) continue;
    const SummaryStats &s = slot.stats;
    bool sent;
    if (s.samples == 0) {
      sent = queueDiscord("📊 **[%s] สรุป %u นาทีที่ผ่านมา**\n❗ ไม่ได้รับข้อมูลจาก node นี้เลย",
                          slot.nodeId, periodMin);
    } else {
      char temp[160] = "🌡️ อุณหภูมิ: ไม่มีข้อมูล";
      if (s.tempCount > 0) {
        snprintf(temp, sizeof(temp), "🌡️ อุณหภูมิเฉลี่ย %.1f°C (%.1f–%.1f)",
                 s.tempSum / s.tempCount, s.tempMin, s.tempMax);
      }
      char hum[128] = "💧 ความชื้น: ไม่มีข้อมูล";
      if (s.humCount > 0) snprintf(hum, sizeof(hum), "💧 ความชื้นเฉลี่ย %.0f%%", s.humSum / s.humCount);
      sent = queueDiscord("📊 **[%s] สรุป %u นาทีที่ผ่านมา**\n%s\n%s\n"
                          "👤 มีคนอยู่ %lu นาที\n⚡ ห้องว่างแต่แอร์/ไฟ ON %lu นาที\n📨 ข้อมูล %lu ครั้ง",
                          slot.nodeId, periodMin, temp, hum,
                          static_cast<unsigned long>(s.occupiedMs / 60000UL),
                          static_cast<unsigned long>(s.wastingMs / 60000UL),
                          static_cast<unsigned long>(s.samples));
    }
    if (sent) slot.stats = SummaryStats{};
  }
}

void notifyWifiChanges(uint32_t now) {
  static bool wasConnected = false;
  static bool everConnected = false;
  static uint32_t disconnectedAt = 0;
  const bool connected = WiFi.status() == WL_CONNECTED;
  if (connected == wasConnected) return;
  wasConnected = connected;

  if (!connected) {
    disconnectedAt = now;
    return;
  }
  if (!everConnected) {
    everConnected = true;
    queueDiscord("🟢 **Gateway ออนไลน์แล้ว**\nWi-Fi: %s · สัญญาณ %d dBm",
                 WiFi.SSID().c_str(), WiFi.RSSI());
  } else if (now - disconnectedAt >= kMinOfflineReportMs) {
    queueDiscord("🔄 **Gateway กลับมาออนไลน์**\nหลุดไป %lu วินาที · สัญญาณ %d dBm",
                 static_cast<unsigned long>((now - disconnectedAt) / 1000UL), WiFi.RSSI());
  }
}

void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int length) {
  if (length != sizeof(NodeMsg)) return;

  ReceivedPacket packet;
  memcpy(&packet.reading, data, sizeof(packet.reading));
  memcpy(packet.mac, info->src_addr, sizeof(packet.mac));
  xQueueSend(radioQueue, &packet, 0);
}

bool validNodeId(const char *id) {
  for (size_t i = 0; i < NODE_ID_LEN; ++i) {
    const char ch = id[i];
    if (ch == '\0') return i > 0;
    if ((ch < 'A' || ch > 'Z') && (ch < 'a' || ch > 'z') &&
        (ch < '0' || ch > '9') && ch != '_' && ch != '-') {
      return false;
    }
  }
  return false;
}

bool recentlyAccepted(const ReceivedPacket &packet, uint32_t now) {
  for (const RecentPacket &entry : recent) {
    if (now - entry.acceptedAt <= kDuplicateWindowMs &&
        packet.reading.seq == entry.packet.reading.seq &&
        strcmp(packet.reading.node_id, entry.packet.reading.node_id) == 0 &&
        memcmp(packet.mac, entry.packet.mac, sizeof(packet.mac)) == 0) {
      return true;
    }
  }
  return false;
}

bool ensurePeer(const uint8_t *mac) {
  if (esp_now_is_peer_exist(mac)) return true;

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, mac, sizeof(peer.peer_addr));
  peer.ifidx = WIFI_IF_STA;
  // The station follows the connected router's Wi-Fi channel.
  peer.channel = 0;
  const esp_err_t result = esp_now_add_peer(&peer);
  if (result != ESP_OK) Serial.printf("ESP-NOW add peer failed (%d)\n", result);
  return result == ESP_OK;
}

void acknowledge(const ReceivedPacket &packet) {
  AckMsg ack = {};
  ack.ver = AIRTOMIC_MSG_VER;
  memcpy(ack.node_id, packet.reading.node_id, sizeof(ack.node_id));
  ack.seq = packet.reading.seq;
  const esp_err_t result = esp_now_send(
      packet.mac, reinterpret_cast<const uint8_t *>(&ack), sizeof(ack));
  if (result != ESP_OK) Serial.printf("ESP-NOW ACK failed (%d)\n", result);
}

bool tryTriggerAutoOff(bool shouldTurnOff, airtomic_servo::Target target,
                       const char *nodeId, bool isActuatorNode) {
  if (!shouldTurnOff || !isActuatorNode || !airtomic_servo::isServoConfigured(target)) {
    return false;
  }
  return airtomic_servo::triggerServoOff(
      target, airtomic_servo::TriggerSource::AiAutoOff, nodeId);
}

void processPendingRemoteNotifications() {
  if (remoteCmdQueue == nullptr) return;
  RemoteCmdEvent ev;
  while (xQueueReceive(remoteCmdQueue, &ev, 0) == pdPASS) {
    NodeAiSlot *slot = getSlotForNode(ev.nodeId);
    if (slot != nullptr) {
      const uint64_t nowAiMs = static_cast<uint64_t>(esp_timer_get_time() / 1000ULL);
      slot->engine.notifyRemoteOffTriggered(ev.ac, ev.light, nowAiMs);
    }
  }
}

void flushPendingClear(const char *nodeId, RemoteTargetState &state) {
  if (state.pendingClear &&
      clearRemoteOffCommand(nodeId, airtomic_servo::targetToString(state.target))) {
    state.pendingClear = false;
  }
}

void processRemoteTargetState(const char *nodeId, bool requestedOff,
                              RemoteTargetState &state, bool &outNotified) {
  outNotified = false;
  if (state.pendingClear || !requestedOff) return;

  const char *targetName = airtomic_servo::targetToString(state.target);
  const char *name = targetThai(state.target);
  if (!airtomic_servo::isServoConfigured(state.target)) {
    Serial.printf("Remote CMD %s %s=OFF skipped (no servo wired); clearing cmd\n",
                  nodeId, targetName);
    state.pendingClear = !clearRemoteOffCommand(nodeId, targetName);
    queueDiscord("⚠️ **[%s] Dashboard สั่ง%s OFF**\nไม่ได้กด: ยังไม่ได้ต่อ servo", nodeId, name);
    return;
  }
  if (airtomic_servo::isServoEmergencyStopped()) {
    Serial.printf("Remote CMD %s %s=OFF rejected (emergency stop); clearing cmd\n",
                  nodeId, targetName);
    state.pendingClear = !clearRemoteOffCommand(nodeId, targetName);
    queueDiscord("⛔ **[%s] Dashboard สั่ง%s OFF**\nไม่ได้กด: servo หยุดฉุกเฉินอยู่", nodeId, name);
    return;
  }

  if (airtomic_servo::triggerServoOff(
          state.target, airtomic_servo::TriggerSource::RemoteCmd, nodeId)) {
    outNotified = true;
    state.pendingClear = !clearRemoteOffCommand(nodeId, targetName);
    queueDiscord("🖐️ **[%s] Dashboard สั่ง%s OFF**\nservo กดสวิตช์แล้ว", nodeId, name);
  } else {
    Serial.printf("Remote CMD %s %s=OFF deferred (servo busy/cooldown)\n",
                  nodeId, targetName);
  }
}

void handleRemoteCommands(RemoteTargetState &acState, RemoteTargetState &lightState) {
  flushPendingClear(kActuatorNodeId, acState);
  flushPendingClear(kActuatorNodeId, lightState);
  if (acState.pendingClear || lightState.pendingClear) return;

  RemoteOffCommand cmd;
  if (!pollRemoteOffCommands(kActuatorNodeId, cmd)) return;
  if (!cmd.turnOffAc && !cmd.turnOffLight) return;

  bool acNotified = false;
  bool lightNotified = false;
  processRemoteTargetState(kActuatorNodeId, cmd.turnOffAc, acState, acNotified);
  processRemoteTargetState(kActuatorNodeId, cmd.turnOffLight, lightState, lightNotified);

  if ((acNotified || lightNotified) && remoteCmdQueue != nullptr) {
    RemoteCmdEvent ev = {};
    std::strncpy(ev.nodeId, kActuatorNodeId, NODE_ID_LEN - 1);
    ev.nodeId[NODE_ID_LEN - 1] = '\0';
    ev.ac = acNotified;
    ev.light = lightNotified;
    xQueueSend(remoteCmdQueue, &ev, 0);
  }
}

void handlePacket(const ReceivedPacket &packet) {
  const NodeMsg &reading = packet.reading;
  if (reading.ver != AIRTOMIC_MSG_VER || !validNodeId(reading.node_id) ||
      reading.vib > 1 || !ensurePeer(packet.mac)) {
    return;
  }
  const uint32_t now = millis();
  if (recentlyAccepted(packet, now)) {
    acknowledge(packet);
    return;
  }
  if (cloudTaskStarted && uxQueueSpacesAvailable(cloudQueue) == 0) {
    Serial.println("Firebase queue full; reading not accepted");
    return;
  }

  PendingUpload upload = {};
  upload.reading = reading;
  {
    timeval tv;
    gettimeofday(&tv, nullptr);
    if (tv.tv_sec > 1700000000) upload.rxEpochMs = static_cast<int64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000;
  }
  // HC-SR04 is wired to this Gateway beside the door; consume its latched min distance only for the physical room node.
  const bool isActuatorNode =
      (std::strncmp(reading.node_id, kActuatorNodeId, NODE_ID_LEN) == 0);
  upload.local = readLocalSensors(isActuatorNode);
  if (isActuatorNode) {
    upload.reading.dist = upload.local.distCm;
  }
  snprintf(upload.historyId, sizeof(upload.historyId),
           "%08" PRIx32 "%08" PRIx32 "-%08" PRIx32,
           bootIdHigh, bootIdLow, ++uploadSequence);

  const uint64_t nowAiMs = static_cast<uint64_t>(esp_timer_get_time() / 1000ULL);
  airtomic_ai::RoomDecision decision;
  NodeAiSlot *slot = getSlotForNode(reading.node_id);
  if (slot != nullptr) {
    airtomic_ai::AirtomicRuleEngine *aiEngine = &slot->engine;
    airtomic_ai::SensorInput aiInput;
    aiInput.timestampMs = nowAiMs;
    aiInput.tempC = upload.reading.temp;
    aiInput.humPct = upload.reading.hum;
    aiInput.vib = static_cast<int8_t>(upload.reading.vib);
    aiInput.distCm = upload.reading.dist;
    aiInput.pir = static_cast<int8_t>(upload.local.pir);
    aiInput.lightRaw = static_cast<int16_t>(upload.local.lightRaw);
    aiInput.bleScannerEnabled = false;  // Enable and pass RSSI once BLE scanner is added.
    aiInput.rssi = -127;
    decision = aiEngine->update(aiInput);

    // Notify before any early return below, since some AI events fire only once.
    notifyAiEvents(*slot, decision, now);
    notifyDeviceChanges(*slot, decision, now);
    notifyClimate(*slot, upload.reading);
    accumulateStats(*slot, upload.reading, decision, now);
  }

  upload.ai.state = airtomic_ai::roomStateToString(decision.state);
  upload.ai.conf = decision.confidence;
  upload.ai.acOn = decision.acOn;
  upload.ai.lightOn = decision.lightOn;
  upload.ai.rssi = static_cast<int>(lroundf(decision.smoothedRssi));

  if (cloudTaskStarted && xQueueSend(cloudQueue, &upload, 0) != pdPASS) return;

  recent[recentIndex] = {packet, now};
  recentIndex = (recentIndex + 1) % kRecentCount;
  acknowledge(packet);
  lastPacketLedWinkMs = now;
  hasPacketLedWink = true;

  Serial.printf(
      "AI %s #%lu | state=%s conf=%.2f ac=%s light=%s | LDR=%d PIR=%d dist=%.1f vib=%u%s\n",
      reading.node_id,
      static_cast<unsigned long>(reading.seq),
      upload.ai.state,
      upload.ai.conf,
      upload.ai.acOn ? "ON" : "OFF",
      upload.ai.lightOn ? "ON" : "OFF",
      upload.local.lightRaw,
      upload.local.pir,
      upload.reading.dist,
      upload.reading.vib,
      decision.wastingEnergy ? " [WASTING]" : "");
  if (decision.doorOpenTooLong) {
    Serial.printf("AI %s ALERT: door open too long (baseline=%.1f cm)\n",
                  reading.node_id, decision.doorBaselineCm);
  }
  if (decision.shouldAlert) {
    Serial.printf("AI %s ALERT: ABSENT & wasting energy\n", reading.node_id);
  }
  if (decision.shouldTurnOffAc || decision.shouldTurnOffLight) {
    const bool triggeredAc = tryTriggerAutoOff(
        decision.shouldTurnOffAc, airtomic_servo::Target::Ac, reading.node_id, isActuatorNode);
    const bool triggeredLight = tryTriggerAutoOff(
        decision.shouldTurnOffLight, airtomic_servo::Target::Light, reading.node_id, isActuatorNode);

    if ((triggeredAc || triggeredLight) && slot != nullptr) {
      slot->engine.notifyAutoOffTriggered(triggeredAc, triggeredLight, nowAiMs);
    }
    if (triggeredAc || triggeredLight) {
      queueDiscord("🤖 **[%s] AI สั่ง%s%s%s OFF อัตโนมัติ**\nไม่มีคนอยู่ · servo กดสวิตช์แล้ว",
                   reading.node_id, triggeredAc ? "แอร์" : "",
                   triggeredAc && triggeredLight ? "และ" : "", triggeredLight ? "ไฟ" : "");
    }

    const bool dryRunAc = decision.shouldTurnOffAc && !triggeredAc;
    const bool dryRunLight = decision.shouldTurnOffLight && !triggeredLight;
    if (dryRunAc || dryRunLight) {
      Serial.printf("AI %s AUTO-OFF (dry-run/deferred): ac=%d light=%d\n",
                    reading.node_id, dryRunAc ? 1 : 0, dryRunLight ? 1 : 0);
      // Without a press the AI asks again on every packet, so rate-limit this message.
      if (slot != nullptr && cooldownPassed(*slot, kAlertAutoOffSkipped, now) &&
          queueDiscord("🤖 **[%s] AI ต้องการสั่ง%s%s%s OFF**\nไม่ได้กด: %s",
                       reading.node_id, dryRunAc ? "แอร์" : "",
                       dryRunAc && dryRunLight ? "และ" : "", dryRunLight ? "ไฟ" : "",
                       !isActuatorNode ? "ไม่มี servo สำหรับ node นี้"
                       : airtomic_servo::isServoEmergencyStopped() ? "servo หยุดฉุกเฉินอยู่"
                       : "servo ไม่ว่าง/ยังไม่ได้ต่อ")) {
        markAlerted(*slot, kAlertAutoOffSkipped, now);
      }
    }
  }
}

void uploadTask(void *) {
  RemoteTargetState acState{airtomic_servo::Target::Ac};
  RemoteTargetState lightState{airtomic_servo::Target::Light};
  uint32_t lastCmdPollMs = 0;
  bool hasPolledOnce = false;

  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    bool uploadFailed = false;
    PendingUpload upload;
    if (xQueuePeek(cloudQueue, &upload, pdMS_TO_TICKS(250)) == pdPASS) {
      if (publishToFirebase(upload.reading,
                            upload.historyId,
                            upload.local.lightRaw,
                            upload.local.pir,
                            upload.ai,
                            upload.rxEpochMs)) {
        Serial.printf("Firebase saved %s #%lu (%s %.2f)\n",
                      upload.reading.node_id,
                      static_cast<unsigned long>(upload.reading.seq),
                      upload.ai.state,
                      upload.ai.conf);
        xQueueReceive(cloudQueue, &upload, 0);
      } else {
        uploadFailed = true;
      }
    }

    const uint32_t now = millis();
    if (!uploadFailed && (!hasPolledOnce || now - lastCmdPollMs >= kCmdPollIntervalMs)) {
      hasPolledOnce = true;
      handleRemoteCommands(acState, lightState);
      lastCmdPollMs = millis();
    }

    if (uploadFailed) {
      vTaskDelay(pdMS_TO_TICKS(3000));
    }
  }
}

// Owns aiSlots: the only task that touches AI engines, notification state and summary
// stats, so none of that needs a mutex. Other tasks talk to it only through queues.
void aiControlTask(void *) {
  uint32_t lastSummaryMs = millis();
  for (;;) {
    ReceivedPacket packet;
    if (xQueueReceive(radioQueue, &packet, pdMS_TO_TICKS(kAiIdleWakeMs)) == pdPASS) {
      handlePacket(packet);
    }
    processPendingRemoteNotifications();
    const uint32_t now = millis();
    if (now - lastSummaryMs >= kSummaryIntervalMs) {
      lastSummaryMs = now;
      sendSummaries();
    }
  }
}

// Debounced BOOT button: each press toggles the servo E-Stop.
void pollEStopButton(uint32_t now) {
  static bool stableLevel = HIGH;
  static bool lastRaw = HIGH;
  static uint32_t lastChangeMs = 0;
  const bool raw = digitalRead(kEStopButtonPin);
  if (raw != lastRaw) {
    lastRaw = raw;
    lastChangeMs = now;
  }
  if (raw != stableLevel && now - lastChangeMs >= kEStopDebounceMs) {
    stableLevel = raw;
    if (stableLevel == LOW) {
      airtomic_servo::setServoEmergencyStop(!airtomic_servo::isServoEmergencyStopped());
    }
  }
}

// Serial Monitor commands: "STOP" engages E-Stop, "RESUME" clears it (case-insensitive).
void pollSerialCommands() {
  static char line[16];
  static size_t len = 0;
  while (Serial.available() > 0) {
    const char ch = static_cast<char>(Serial.read());
    if (ch != '\n' && ch != '\r') {
      if (len < sizeof(line) - 1) line[len++] = ch;
      continue;
    }
    if (len == 0) continue;
    line[len] = '\0';
    len = 0;
    if (strcasecmp(line, "STOP") == 0) {
      airtomic_servo::setServoEmergencyStop(true);
    } else if (strcasecmp(line, "RESUME") == 0) {
      airtomic_servo::setServoEmergencyStop(false);
    } else {
      Serial.printf("Unknown command '%s' (use STOP or RESUME)\n", line);
    }
  }
}

void discordTask(void *) {
  static AlertMsg msg;  // static: keep the 640-byte buffers off the task stack
  static char out[sizeof(msg.text) + 192];
  for (;;) {
    if (xQueueReceive(alertQueue, &msg, portMAX_DELAY) != pdPASS) continue;

    bool sent = false, badRequest = false;
    for (int attempt = 1; attempt <= kDiscordMaxAttempts; ++attempt) {
      while (WiFi.status() != WL_CONNECTED) vTaskDelay(pdMS_TO_TICKS(500));
      // Log-style last line with the event time in Thai time (UTC+7, no DST), so a
      // message stuck in the queue or retried still shows when it actually happened.
      const uint32_t delayMs = millis() - msg.queuedMs;
      // Firebase normally starts NTP; start it here too so a Discord-only setup gets real times.
      static bool ntpStarted = false;
      if (!ntpStarted && time(nullptr) < kMinValidEpoch) {
        configTime(0, 0, "pool.ntp.org", "time.google.com");
        ntpStarted = true;
      }
      // Queued before NTP synced: work the event time back from the measured delay.
      if (msg.eventTime == 0 && time(nullptr) >= kMinValidEpoch) {
        msg.eventTime = time(nullptr) - static_cast<time_t>(delayMs / 1000);
      }
      int n;
      if (msg.eventTime) {
        const time_t thai = msg.eventTime + kThaiUtcOffsetSec;
        struct tm t;
        gmtime_r(&thai, &t);
        n = snprintf(out, sizeof(out), "%s\nเมื่อเวลา %02d:%02d:%02d วันที่ %02d/%02d/%04d",
                     msg.text, t.tm_hour, t.tm_min, t.tm_sec, t.tm_mday, t.tm_mon + 1,
                     t.tm_year + 1900);
      } else {
        n = snprintf(out, sizeof(out), "%s\nเมื่อเวลา: ยังไม่ซิงก์เวลา (บูตมา %lu วินาที)",
                     msg.text, static_cast<unsigned long>(msg.queuedMs / 1000));
      }
      if (delayMs >= kReportDelayMs && n > 0 && n < static_cast<int>(sizeof(out))) {
        snprintf(out + n, sizeof(out) - n, " · ⚠️ ส่งช้า %lu วินาที",
                 static_cast<unsigned long>(delayMs / 1000));
      }
      const int status = sendDiscord(out);
      if (status >= 200 && status < 300) {
        Serial.println("Discord message sent");
        sent = true;
        break;
      }
      Serial.printf("Discord send failed (%d), attempt %d/%d\n",
                    status, attempt, kDiscordMaxAttempts);
      // 4xx other than 429 (rate limit) means a bad webhook; retrying won't help.
      if (status >= 400 && status < 500 && status != 429) {
        badRequest = true;
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(5000 * attempt));
    }
    // Network/TLS failures: requeue instead of silently losing the alert. The original event
    // time is kept, so it arrives late with "ส่งช้า" rather than not at all.
    // ponytail: no retry cap; if Discord stays down the queue fills and new alerts are dropped (logged).
    if (!sent && !badRequest && xQueueSendToBack(alertQueue, &msg, 0) != pdPASS) {
      Serial.println("Discord queue full; failed message dropped");
    }
    // Stay well under Discord's webhook rate limit (about 5 requests / 2 s).
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}
}  // namespace

void setup() {
  Serial.begin(115200);
  pinMode(kStatusLedPin, OUTPUT);
  digitalWrite(kStatusLedPin, HIGH);
  beginLocalSensors();
  airtomic_servo::beginServoActuators();
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);
  Serial.printf("Gateway STA MAC %s\n", WiFi.macAddress().c_str());

  bootIdHigh = esp_random();
  bootIdLow = esp_random();
  radioQueue = xQueueCreate(8, sizeof(ReceivedPacket));
  cloudQueue = xQueueCreate(kCloudQueueDepth, sizeof(PendingUpload));
  remoteCmdQueue = xQueueCreate(kRemoteCmdQueueDepth, sizeof(RemoteCmdEvent));
  if (radioQueue == nullptr || cloudQueue == nullptr || remoteCmdQueue == nullptr) {
    Serial.println("Gateway queue allocation failed");
    return;
  }
  if (esp_now_init() != ESP_OK || esp_now_register_recv_cb(onReceive) != ESP_OK) {
    Serial.println("Gateway ESP-NOW initialization failed");
  }

  if (cloudWifiSsid()[0] != '\0') {
    WiFi.begin(cloudWifiSsid(), cloudWifiPassword());
  }
  // Discord alerts only need Wi-Fi, so they work even without Firebase.
  if (discordConfigured()) {
    alertQueue = xQueueCreate(kAlertQueueDepth, sizeof(AlertMsg));
    if (alertQueue == nullptr ||
        xTaskCreate(discordTask, "Discord", 8192, nullptr, kDiscordTaskPriority, nullptr) != pdPASS) {
      Serial.println("Discord task creation failed");
      if (alertQueue != nullptr) vQueueDelete(alertQueue);
      alertQueue = nullptr;
    } else {
      Serial.println("Discord alerts enabled");
    }
  }
  if (!cloudConfigured()) {
    Serial.println("Set Wi-Fi and Firebase in include/gateway_secrets.h (running AI + Serial only)");
  } else if (xTaskCreate(uploadTask, "Firebase", 8192, nullptr, kUploadTaskPriority, nullptr) == pdPASS) {
    cloudTaskStarted = true;
  } else {
    Serial.println("Firebase task creation failed");
  }
  // Created last so cloudTaskStarted is final before the first packet is handled.
  if (xTaskCreate(aiControlTask, "AiControl", kAiControlStackBytes, nullptr,
                  kAiControlTaskPriority, nullptr) != pdPASS) {
    Serial.println("AI control task creation failed");
  }
  pinMode(kEStopButtonPin, INPUT_PULLUP);
  Serial.printf("Manual E-Stop: press BOOT (GPIO%u) or type STOP / RESUME. Free heap %u B\n",
                kEStopButtonPin, static_cast<unsigned>(ESP.getFreeHeap()));
}

void loop() {
  static int lastChannel = 0;
  const int channel = WiFi.status() == WL_CONNECTED ? WiFi.channel() : 0;
  if (channel != lastChannel) {
    if (channel > 0) {
      Serial.printf("Gateway STA MAC %s, Wi-Fi channel %d\n", WiFi.macAddress().c_str(), channel);
    } else {
      Serial.println("Gateway Wi-Fi disconnected");
    }
    lastChannel = channel;
  }

  // Light housekeeping only (priority 1). Packets + AI run in aiControlTask.
  const uint32_t now = millis();
  maintainWifi(now);
  updateStatusLed(now);
  notifyWifiChanges(now);  // queueDiscord() is a thread-safe queue send
  pollEStopButton(now);
  pollSerialCommands();
  pollDoorDistance();
  otaLoop(now);  // E6: OTA upload + confirm/rollback of a new image
  vTaskDelay(pdMS_TO_TICKS(10));
}
