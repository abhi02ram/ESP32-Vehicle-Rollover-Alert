// secrets.example.h
// -----------------------------------------------------------------------------
// TEMPLATE ONLY - contains no real credentials.
//
// 1. Copy this file to "secrets.h" in the same folder as rollover_alert.ino.
// 2. Replace the placeholder values below with your own.
// 3. Never commit secrets.h - it is listed in .gitignore.
//
// Keep the #define format: the sketch checks at compile time that all four
// values exist.
// -----------------------------------------------------------------------------

#pragma once

// Wi-Fi (the ESP32 supports 2.4 GHz networks only)
#define WIFI_SSID          "YOUR_WIFI_NAME"
#define WIFI_PASSWORD      "YOUR_WIFI_PASSWORD"

// Telegram bot token from @BotFather, e.g. "123456789:ABCdefGhIJKlmNoPQRstuVWxyz"
#define TELEGRAM_BOT_TOKEN "YOUR_BOT_TOKEN"

// Your chat ID (a number, as text). Group chat IDs start with a minus sign.
#define TELEGRAM_CHAT_ID   "YOUR_CHAT_ID"
