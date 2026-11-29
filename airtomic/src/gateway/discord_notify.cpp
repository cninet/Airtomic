#include "discord_notify.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <cstring>

// discord.com chains to GTS Root R4 (checked with openssl on 2026-11-29),
// which is already bundled for Firebase.
#include "firebase_certs.h"

#if __has_include("gateway_secrets.h")
#include "gateway_secrets.h"
#else
#include "gateway_secrets.example.h"
#endif

// Older gateway_secrets.h files predate Discord support.
#ifndef DISCORD_WEBHOOK_URL
#define DISCORD_WEBHOOK_URL ""
#endif

bool discordConfigured() {
  return WIFI_SSID[0] &&
         strncmp(DISCORD_WEBHOOK_URL, "https://discord.com/api/webhooks/", 33) == 0;
}

int sendDiscord(const char *content) {
  if (!discordConfigured()) return HTTPC_ERROR_CONNECTION_REFUSED;

  JsonDocument doc;
  doc["content"] = content;
  doc["username"] = "Airtomic";
  doc["allowed_mentions"]["parse"].to<JsonArray>();  // never ping @everyone
  String body;
  serializeJson(doc, body);

  WiFiClientSecure tls;
  tls.setCACert(GOOGLE_ROOT_CAS);
  tls.setHandshakeTimeout(5);

  HTTPClient http;
  http.setConnectTimeout(3500);
  http.setTimeout(5000);
  http.setReuse(false);
  if (!http.begin(tls, DISCORD_WEBHOOK_URL)) return HTTPC_ERROR_CONNECTION_REFUSED;
  http.addHeader("Content-Type", "application/json");
  const int status = http.POST(body);
  http.end();
  return status;
}
