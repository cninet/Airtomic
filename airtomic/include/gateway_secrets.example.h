#pragma once

// Copy this file to include/gateway_secrets.h and fill in the gateway's settings.
#define WIFI_SSID ""
#define WIFI_PASS ""

// Use the Realtime Database base HTTPS URL from the Firebase console.
#define FB_DB_URL ""
#define FB_API_KEY ""

// Dedicated Firebase Authentication user with access to this gateway's data.
#define FB_EMAIL ""
#define FB_PASSWORD ""

// Optional. Discord channel > Edit Channel > Integrations > Webhooks > Copy URL.
// Leave empty to disable alerts. Treat it as a secret: anyone with it can post.
// Put the real URL only in gateway_secrets.h (gitignored), never in this file.
#define DISCORD_WEBHOOK_URL ""

// Optional. Password for Wi-Fi firmware updates (OTA, env:gateway_ota). Leave empty to disable OTA.
// Set AIRTOMIC_OTA_PASSWORD before running `pio run -e gateway_ota -t upload`:
//   PowerShell: $env:AIRTOMIC_OTA_PASSWORD="<same value>"
//   CMD:        set AIRTOMIC_OTA_PASSWORD=<same value>
//   Bash:       AIRTOMIC_OTA_PASSWORD=<same value> pio run -e gateway_ota -t upload
#define OTA_PASSWORD ""
