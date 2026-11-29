#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/queue.h>

#include <cinttypes>
#include <cmath>
#include <cstring>

#include "AirtomicRuleAI.h"
#include "discord_notify.h"
#include "firebase_cloud.h"
#include "local_sensors.h"
#include "messages.h"

namespace {
constexpr size_t kRecentCount = 16;
constexpr uint32_t kDuplicateWindowMs = ACK_TIMEOUT_MS * (MAX_RETRIES + 1) + 300;
constexpr size_t kCloudQueueDepth = 32;
constexpr size_t kMaxAiNodes = 8;
// Set true during live demo to use 30s ABSENT confirmation instead of 3 minutes.
constexpr bool kUseDemoFastAi = false;
constexpr size_t kAlertQueueDepth = 8;
// Minimum gap between two Discord alerts of the same kind for the same node.
constexpr uint32_t kAlertCooldownMs = 10UL * 60 * 1000;
constexpr int kDiscordMaxAttempts = 3;

enum AlertKind : uint8_t { kAlertWasting = 0, kAlertDoorOpen = 1, kAlertKindCount };

struct AlertMsg {
  char nodeId[NODE_ID_LEN];
  AlertKind kind;
  float doorBaselineCm;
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
};

QueueHandle_t radioQueue = nullptr;
QueueHandle_t cloudQueue = nullptr;
QueueHandle_t alertQueue = nullptr;
RecentPacket recent[kRecentCount] = {};
size_t recentIndex = 0;
NodeAiSlot aiSlots[kMaxAiNodes];
bool cloudTaskStarted = false;
uint32_t bootIdHigh = 0;
uint32_t bootIdLow = 0;
uint32_t uploadSequence = 0;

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

// Queues a Discord alert unless the same kind fired for this node recently.
// Non-blocking: the HTTPS request happens in discordTask.
void queueAlert(NodeAiSlot &slot, AlertKind kind, float doorBaselineCm, uint32_t now) {
  if (alertQueue == nullptr) return;
  if (slot.alerted[kind] && now - slot.lastAlertMs[kind] < kAlertCooldownMs) return;

  AlertMsg alert = {};
  std::strncpy(alert.nodeId, slot.nodeId, NODE_ID_LEN - 1);
  alert.kind = kind;
  alert.doorBaselineCm = doorBaselineCm;
  if (xQueueSend(alertQueue, &alert, 0) != pdPASS) {
    Serial.println("Discord alert queue full; alert dropped");
    return;
  }
  slot.alerted[kind] = true;
  slot.lastAlertMs[kind] = now;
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
  upload.local = readLocalSensors();
  snprintf(upload.historyId, sizeof(upload.historyId),
           "%08" PRIx32 "%08" PRIx32 "-%08" PRIx32,
           bootIdHigh, bootIdLow, ++uploadSequence);

  airtomic_ai::RoomDecision decision;
  NodeAiSlot *slot = getSlotForNode(reading.node_id);
  if (slot != nullptr) {
    airtomic_ai::AirtomicRuleEngine *aiEngine = &slot->engine;
    airtomic_ai::SensorInput aiInput;
    aiInput.timestampMs = static_cast<uint64_t>(esp_timer_get_time() / 1000ULL);
    aiInput.tempC = reading.temp;
    aiInput.humPct = reading.hum;
    aiInput.vib = static_cast<int8_t>(reading.vib);
    aiInput.distCm = reading.dist;
    aiInput.pir = static_cast<int8_t>(upload.local.pir);
    aiInput.lightRaw = static_cast<int16_t>(upload.local.lightRaw);
    aiInput.bleScannerEnabled = false;  // Enable and pass RSSI once BLE scanner is added.
    aiInput.rssi = -127;
    decision = aiEngine->update(aiInput);

    // Queue alerts before any early return below: shouldAlert fires only once
    // per absence. doorOpenTooLong stays true while the door is open, so only
    // alert on its rising edge.
    if (decision.shouldAlert) queueAlert(*slot, kAlertWasting, 0.0f, now);
    if (decision.doorOpenTooLong && !slot->doorWasOpen) {
      queueAlert(*slot, kAlertDoorOpen, decision.doorBaselineCm, now);
    }
    slot->doorWasOpen = decision.doorOpenTooLong;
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
      reading.dist,
      reading.vib,
      decision.wastingEnergy ? " [WASTING]" : "");
  if (decision.doorOpenTooLong) {
    Serial.printf("AI %s ALERT: door open too long (baseline=%.1f cm)\n",
                  reading.node_id, decision.doorBaselineCm);
  }
  if (decision.shouldAlert) {
    Serial.printf("AI %s ALERT: ABSENT & wasting energy\n", reading.node_id);
  }
  if (decision.shouldTurnOffAc || decision.shouldTurnOffLight) {
    // Do not call aiEngine->notifyAutoOffTriggered() until a physical servo actuator is wired.
    Serial.printf("AI %s AUTO-OFF (dry-run, no servo): ac=%d light=%d\n",
                  reading.node_id,
                  decision.shouldTurnOffAc ? 1 : 0,
                  decision.shouldTurnOffLight ? 1 : 0);
  }
}

void uploadTask(void *) {
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    PendingUpload upload;
    if (xQueuePeek(cloudQueue, &upload, pdMS_TO_TICKS(250)) != pdPASS) continue;
    if (publishToFirebase(upload.reading,
                          upload.historyId,
                          upload.local.lightRaw,
                          upload.local.pir,
                          upload.ai)) {
      Serial.printf("Firebase saved %s #%lu (%s %.2f)\n",
                    upload.reading.node_id,
                    static_cast<unsigned long>(upload.reading.seq),
                    upload.ai.state,
                    upload.ai.conf);
      xQueueReceive(cloudQueue, &upload, 0);
    } else {
      vTaskDelay(pdMS_TO_TICKS(3000));
    }
  }
}

void formatAlert(const AlertMsg &alert, char *out, size_t size) {
  switch (alert.kind) {
    case kAlertWasting:
      snprintf(out, size,
               "⚠️ **[%s] ไม่มีคนอยู่ แต่แอร์/ไฟยังเปิดอยู่**\nกรุณาตรวจสอบและปิดเพื่อประหยัดพลังงาน",
               alert.nodeId);
      break;
    case kAlertDoorOpen:
      snprintf(out, size,
               "🚪 **[%s] ประตูเปิดค้างนานเกินไป**\n(ระยะปกติ %.0f cm)",
               alert.nodeId, alert.doorBaselineCm);
      break;
    default:
      snprintf(out, size, "[%s] Airtomic alert", alert.nodeId);
  }
}

void discordTask(void *) {
  for (;;) {
    AlertMsg alert;
    if (xQueueReceive(alertQueue, &alert, portMAX_DELAY) != pdPASS) continue;

    char content[256];
    formatAlert(alert, content, sizeof(content));
    for (int attempt = 1; attempt <= kDiscordMaxAttempts; ++attempt) {
      while (WiFi.status() != WL_CONNECTED) vTaskDelay(pdMS_TO_TICKS(500));
      const int status = sendDiscord(content);
      if (status >= 200 && status < 300) {
        Serial.printf("Discord alert sent for %s\n", alert.nodeId);
        break;
      }
      Serial.printf("Discord alert failed (%d), attempt %d/%d\n",
                    status, attempt, kDiscordMaxAttempts);
      // 4xx other than 429 (rate limit) means a bad webhook; retrying won't help.
      if (status >= 400 && status < 500 && status != 429) break;
      vTaskDelay(pdMS_TO_TICKS(5000 * attempt));
    }
  }
}
}  // namespace

void setup() {
  Serial.begin(115200);
  beginLocalSensors();
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);
  Serial.printf("Gateway STA MAC %s\n", WiFi.macAddress().c_str());

  bootIdHigh = esp_random();
  bootIdLow = esp_random();
  radioQueue = xQueueCreate(8, sizeof(ReceivedPacket));
  cloudQueue = xQueueCreate(kCloudQueueDepth, sizeof(PendingUpload));
  if (radioQueue == nullptr || cloudQueue == nullptr) {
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
        xTaskCreate(discordTask, "Discord", 8192, nullptr, 1, nullptr) != pdPASS) {
      Serial.println("Discord task creation failed");
      if (alertQueue != nullptr) vQueueDelete(alertQueue);
      alertQueue = nullptr;
    } else {
      Serial.println("Discord alerts enabled");
    }
  }
  if (!cloudConfigured()) {
    Serial.println("Set Wi-Fi and Firebase in include/gateway_secrets.h (running AI + Serial only)");
    return;
  }
  if (xTaskCreate(uploadTask, "Firebase", 8192, nullptr, 1, nullptr) == pdPASS) {
    cloudTaskStarted = true;
  } else {
    Serial.println("Firebase task creation failed");
  }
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

  ReceivedPacket packet;
  if (radioQueue != nullptr && xQueueReceive(radioQueue, &packet, pdMS_TO_TICKS(20)) == pdPASS) {
    handlePacket(packet);
  } else {
    delay(1);
  }
}
