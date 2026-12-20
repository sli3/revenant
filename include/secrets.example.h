// Copy this file to secrets.h and fill it in. secrets.h is git-ignored.
#pragma once

#define WIFI_SSID "your-wifi-name"      // must be a 2.4 GHz network
#define WIFI_PASS "your-wifi-password"

// Shared secret the laptop agent must send. Generate one with:
//   python3 -c 'import secrets; print(secrets.token_hex(16))'
#define SPROUT_TOKEN "change-me"
