#include <Arduino.h>
#include <DHT.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "messages.h"
#include "node_config.h"

#if __has_include("gateway_secrets.h")
#include "gateway_secrets.h"
#endif

namespace {

constexpr uint32_t dhtWarmupMs = 2100;
constexpr uint8_t dhtType = DHT11;
constexpr uint8_t kMinWifiChannel = 1;
constexpr uint8_t kMaxWifiChannel = 13;
constexpr uint8_t kRescanAfterMisses = 3;
constexpr uint32_t kSweepAckTimeoutMs = 150;
static_assert(sizeof(NodeConfig::nodeId) > 1 && sizeof(NodeConfig::nodeId) <= NODE_ID_LEN,
              "Node ID must fit in the ESP-NOW packet");

DHT dht(NodeConfig::dhtPin, dhtType);
portMUX_TYPE vibrationLock = portMUX_INITIALIZER_UNLOCKED;
volatile bool vibrationSeen = false;
uint8_t gatewayMac[6] = {};
std::atomic<uint32_t> acknowledgedSequence{0};
uint32_t sequence = 0;
uint32_t lastReadAt = 0;
uint32_t readIntervalMs = dhtWarmupMs;
bool radioReady = false;
bool espNowInitialized = false;
uint8_t activeChannel = 1;
uint8_t consecutiveMisses = 0;

const char *targetWifiSsid() {
  if (NodeConfig::gatewayWifiSsid[0] != '\0') {
    return NodeConfig::gatewayWifiSsid;
  }
#ifdef WIFI_SSID
  if (WIFI_SSID[0] != '\0') {
    return WIFI_SSID;
  }
#endif
  return "";
}

uint8_t fallbackChannel() {
  if (NodeConfig::wifiChannel >= kMinWifiChannel &&
      NodeConfig::wifiChannel <= kMaxWifiChannel) {
    return NodeConfig::wifiChannel;
  }
  return kMinWifiChannel;
}

void blinkStatusLed(uint8_t count, uint32_t onMs, uint32_t offMs) {
  for (uint8_t i = 0; i < count; ++i) {
    digitalWrite(NodeConfig::statusLedPin, HIGH);
    delay(onMs);
    digitalWrite(NodeConfig::statusLedPin, LOW);
    if (i + 1 < count) {
      delay(offMs);
    }
  }
}

void IRAM_ATTR markVibration() {
  portENTER_CRITICAL_ISR(&vibrationLock);
  vibrationSeen = true;
  portEXIT_CRITICAL_ISR(&vibrationLock);
}

bool takeVibration() {
  portENTER_CRITICAL(&vibrationLock);
  const bool seen = vibrationSeen;
  vibrationSeen = false;
  portEXIT_CRITICAL(&vibrationLock);
  return seen;
}

void onAck(const esp_now_recv_info_t *sender, const uint8_t *data, int length) {
  if (length != sizeof(AckMsg) ||
      std::memcmp(sender->src_addr, gatewayMac, sizeof(gatewayMac)) != 0) {
    return;
  }

  AckMsg ack;
  std::memcpy(&ack, data, sizeof(ack));
  if (ack.ver == AIRTOMIC_MSG_VER &&
      std::strncmp(ack.node_id, NodeConfig::nodeId, NODE_ID_LEN) == 0) {
    acknowledgedSequence.store(ack.seq, std::memory_order_relaxed);
  }
}

bool readGatewayMac() {
  const char *configuredMac = NodeConfig::gatewayMac;
  const uint8_t unsetMac[6] = {};
  return std::strlen(configuredMac) == 17 &&
         std::sscanf(configuredMac, "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx",
                     &gatewayMac[0], &gatewayMac[1], &gatewayMac[2],
                     &gatewayMac[3], &gatewayMac[4], &gatewayMac[5]) == 6 &&
         (gatewayMac[0] & 1) == 0 &&
         std::memcmp(gatewayMac, unsetMac, sizeof(gatewayMac)) != 0;
}

uint8_t scanChannelForSsid(const char *ssid) {
  if (ssid == nullptr || ssid[0] == '\0') {
    return 0;
  }

  Serial.printf("Scanning 2.4 GHz channel for SSID \"%s\"...\n", ssid);
  const int found = WiFi.scanNetworks(false, true);
  uint8_t channel = 0;
  for (int i = 0; i < found; ++i) {
    if (WiFi.SSID(i) == ssid) {
      const int32_t ch = WiFi.channel(i);
      if (ch >= kMinWifiChannel && ch <= kMaxWifiChannel) {
        channel = static_cast<uint8_t>(ch);
        Serial.printf("Found \"%s\" on Wi-Fi channel %u (RSSI %d dBm).\n",
                      ssid, channel, static_cast<int>(WiFi.RSSI(i)));
        break;
      }
    }
  }
  WiFi.scanDelete();
  if (channel == 0) {
    Serial.printf("SSID \"%s\" not found during scan.\n", ssid);
  }
  return channel;
}

bool configureEspNowOnChannel(uint8_t channel) {
  if (espNowInitialized) {
    esp_now_deinit();
    espNowInitialized = false;
  }

  if (!WiFi.mode(WIFI_STA)) {
    Serial.println("Cannot start Wi-Fi in station mode.");
    return false;
  }
  WiFi.disconnect(false, false);
  WiFi.setSleep(false);

  esp_err_t result = esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  if (result != ESP_OK) {
    Serial.printf("Cannot set Wi-Fi channel %u (%s).\n", channel, esp_err_to_name(result));
    return false;
  }

  result = esp_now_init();
  if (result != ESP_OK) {
    Serial.printf("Cannot start ESP-NOW (%s).\n", esp_err_to_name(result));
    return false;
  }
  espNowInitialized = true;

  esp_now_peer_info_t peer = {};
  std::memcpy(peer.peer_addr, gatewayMac, sizeof(gatewayMac));
  peer.ifidx = WIFI_IF_STA;
  peer.channel = channel;
  peer.encrypt = false;
  result = esp_now_add_peer(&peer);
  if (result == ESP_OK) {
    result = esp_now_register_recv_cb(onAck);
  }
  if (result != ESP_OK) {
    Serial.printf("Cannot configure the ESP-NOW link (%s).\n", esp_err_to_name(result));
    esp_now_deinit();
    espNowInitialized = false;
    return false;
  }

  activeChannel = channel;
  return true;
}

bool switchRadioChannel(uint8_t channel) {
  if (!espNowInitialized) {
    return configureEspNowOnChannel(channel);
  }

  esp_err_t result = esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  if (result != ESP_OK) {
    return false;
  }

  esp_now_peer_info_t peer = {};
  std::memcpy(peer.peer_addr, gatewayMac, sizeof(gatewayMac));
  peer.ifidx = WIFI_IF_STA;
  peer.channel = channel;
  peer.encrypt = false;
  result = esp_now_mod_peer(&peer);
  if (result != ESP_OK) {
    return false;
  }

  activeChannel = channel;
  return true;
}

bool startRadio() {
  if (NodeConfig::gatewayMac[0] == '\0') {
    Serial.println("ESP-NOW is disabled until the gateway MAC is set.");
    return false;
  }
  if (!readGatewayMac()) {
    Serial.println("Set the gateway STA MAC in AA:BB:CC:DD:EE:FF format.");
    return false;
  }
  if (!WiFi.mode(WIFI_STA)) {
    Serial.println("Cannot start Wi-Fi in station mode.");
    return false;
  }
  WiFi.disconnect(false, false);
  WiFi.setSleep(false);

  uint8_t channel = scanChannelForSsid(targetWifiSsid());
  if (channel == 0) {
    channel = fallbackChannel();
  }
  if (!configureEspNowOnChannel(channel)) {
    return false;
  }

  Serial.printf("ESP-NOW ready on Wi-Fi channel %u (Gateway %s).\n",
                activeChannel, NodeConfig::gatewayMac);
  return true;
}

bool sendOnceAndWait(const NodeMsg &reading, uint32_t timeoutMs, bool logSendFailure) {
  const esp_err_t result = esp_now_send(
      gatewayMac, reinterpret_cast<const uint8_t *>(&reading), sizeof(reading));
  if (result != ESP_OK && logSendFailure) {
    Serial.printf("ESP-NOW send failed on ch %u (%s).\n",
                  activeChannel, esp_err_to_name(result));
  }

  const uint32_t attemptStartedAt = millis();
  while (millis() - attemptStartedAt < timeoutMs) {
    if (acknowledgedSequence.load(std::memory_order_relaxed) == reading.seq) {
      return true;
    }
    delay(1);
  }
  return acknowledgedSequence.load(std::memory_order_relaxed) == reading.seq;
}

bool sendWithRetry(const NodeMsg &reading) {
  acknowledgedSequence.store(reading.seq - 1, std::memory_order_relaxed);
  for (int attempt = 0; attempt <= MAX_RETRIES; ++attempt) {
    if (acknowledgedSequence.load(std::memory_order_relaxed) == reading.seq) {
      return true;
    }
    if (sendOnceAndWait(reading, ACK_TIMEOUT_MS, true)) {
      return true;
    }
  }
  return acknowledgedSequence.load(std::memory_order_relaxed) == reading.seq;
}

bool recoverGatewayChannel(const NodeMsg &reading) {
  Serial.println("No ACK received repeatedly; searching for gateway channel...");
  const uint8_t previousChannel = activeChannel;

  // 1) Try scanning the configured Gateway Wi-Fi SSID first.
  uint8_t scannedChannel = 0;
  const char *ssid = targetWifiSsid();
  if (ssid[0] != '\0') {
    if (espNowInitialized) {
      esp_now_deinit();
      espNowInitialized = false;
    }
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false, false);
    scannedChannel = scanChannelForSsid(ssid);
  }

  const uint8_t preferredChannel = scannedChannel != 0 ? scannedChannel : previousChannel;
  if (!configureEspNowOnChannel(preferredChannel)) {
    return false;
  }

  if (scannedChannel != 0 && scannedChannel != previousChannel) {
    acknowledgedSequence.store(reading.seq - 1, std::memory_order_relaxed);
    if (sendOnceAndWait(reading, ACK_TIMEOUT_MS, false)) {
      Serial.printf("ESP-NOW synced to SSID channel %u.\n", activeChannel);
      return true;
    }
  }

  // 2) Fallback: sweep all 2.4 GHz channels (handles gateway offline/changed router).
  for (uint8_t ch = kMinWifiChannel; ch <= kMaxWifiChannel; ++ch) {
    if (!switchRadioChannel(ch)) {
      continue;
    }
    acknowledgedSequence.store(reading.seq - 1, std::memory_order_relaxed);
    if (sendOnceAndWait(reading, kSweepAckTimeoutMs, false)) {
      Serial.printf("ESP-NOW found gateway on Wi-Fi channel %u.\n", activeChannel);
      return true;
    }
  }

  // Restore preferred channel if gateway is currently powered off / out of range.
  switchRadioChannel(preferredChannel);
  Serial.printf("Gateway not found on channels %u-%u; staying on ch %u.\n",
                kMinWifiChannel, kMaxWifiChannel, activeChannel);
  return false;
}

}  // namespace

void setup() {
  Serial.begin(115200);
  pinMode(NodeConfig::statusLedPin, OUTPUT);
  digitalWrite(NodeConfig::statusLedPin, HIGH);

  dht.begin();
  Serial.printf("Sensor Node %s (AC) | DHT%u=GPIO%u SW-420=GPIO%u\n",
                NodeConfig::nodeId, dhtType, NodeConfig::dhtPin, NodeConfig::vibrationPin);
  pinMode(NodeConfig::vibrationPin, INPUT);
  attachInterrupt(digitalPinToInterrupt(NodeConfig::vibrationPin), markVibration,
                  NodeConfig::vibrationEdge);

  lastReadAt = millis();
  radioReady = startRadio();
  digitalWrite(NodeConfig::statusLedPin, LOW);
}

void loop() {
  const uint32_t now = millis();
  if (now - lastReadAt < readIntervalMs) {
    delay(5);
    return;
  }
  lastReadAt = now;
  readIntervalMs = NODE_PERIOD_MS;

  NodeMsg reading = {};
  reading.ver = AIRTOMIC_MSG_VER;
  std::memcpy(reading.node_id, NodeConfig::nodeId, sizeof(NodeConfig::nodeId));
  reading.seq = ++sequence;
  const int dhtIdleLevel = digitalRead(NodeConfig::dhtPin);
  reading.temp = dht.readTemperature();
  reading.hum = dht.readHumidity();
  if (isnan(reading.temp) || isnan(reading.hum)) {
    Serial.printf("DHT%u read failed on GPIO%u (DATA idle=%s)\n", dhtType,
                  NodeConfig::dhtPin, dhtIdleLevel == HIGH ? "HIGH" : "LOW");
  }
  // HC-SR04 is wired to the Gateway beside the door; mark unavailable on this node.
  reading.dist = -1.0f;
  reading.vib = takeVibration();

  const char *status = "serial only";
  bool acked = false;
  if (radioReady) {
    acked = sendWithRetry(reading);
    if (acked) {
      consecutiveMisses = 0;
    } else {
      ++consecutiveMisses;
      if (consecutiveMisses >= kRescanAfterMisses) {
        consecutiveMisses = 0;
        acked = recoverGatewayChannel(reading);
      }
    }
    status = acked ? "ACK" : "no ACK";
  }

  Serial.printf("%s ch=%u seq=%lu temp_c=%.1f hum_pct=%.1f vib=%u | %s\n",
                reading.node_id, activeChannel, static_cast<unsigned long>(reading.seq),
                reading.temp, reading.hum, reading.vib, status);

  if (radioReady) {
    if (acked) {
      blinkStatusLed(1, 100, 0);
    } else {
      blinkStatusLed(3, 70, 70);
    }
  }
}
