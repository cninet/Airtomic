#pragma once

#include <Arduino.h>

namespace NodeConfig {

constexpr char nodeId[] = "SN01";

// Leave gatewayMac unset to read sensors over Serial while setting up the gateway.
constexpr char gatewayMac[] = "6C:C8:40:93:8A:A8";
// Optional 2.4 GHz Wi-Fi SSID that the gateway connects to (used to auto-scan channel).
// Leave empty to automatically reuse WIFI_SSID from include/gateway_secrets.h when available.
constexpr char gatewayWifiSsid[] = "";
// Fallback ESP-NOW channel if SSID scan does not find the gateway's Wi-Fi network.
constexpr uint8_t wifiChannel = 11;

// Sensor Node (mounted at the AC): DHT11 + KY-002. HC-SR04 is mounted on the Gateway at the door.
constexpr uint8_t dhtPin = 25;
constexpr uint8_t vibrationPin = 27;
constexpr uint8_t statusLedPin = 2;

// Either transition marks activity, regardless of the module's output polarity.
constexpr int vibrationEdge = CHANGE;

}  // namespace NodeConfig
