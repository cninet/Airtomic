#pragma once

#include <cstdint>

// True when Wi-Fi and DISCORD_WEBHOOK_URL are set in gateway_secrets.h.
bool discordConfigured();

// Posts one message to the configured Discord webhook. Blocking (HTTPS), so
// call it only from a background task, never from the ESP-NOW packet path.
// Returns the HTTP status (204 on success), or a negative HTTPClient error.
int sendDiscord(const char *content);
