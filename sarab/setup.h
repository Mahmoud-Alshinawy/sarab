#pragma once
#include <Arduino.h>

// Saved owner settings (Preferences namespace "sarab"):
// keys "ssid", "pass", "chat_id", "pair_code".
String settingGet(const char* key);
void   settingPut(const char* key, const String& value);
void   settingsClear();

// First-run setup mode: open AP "Sarab-Setup" + captive portal.
void setupModeBegin();
void setupModeLoop();

// Hold BOOT (GPIO0) for 3 s -> clear settings and restart into setup mode.
void resetButtonLoop();
