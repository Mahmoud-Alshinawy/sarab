#pragma once
#include <Arduino.h>

// Core-internal: called only from sarab.ino.
void netSetup();
void netLoop();
bool netPaired();   // true once a Telegram chat_id is saved

// Drops invalid UTF-8 and control chars (keeps '\n'), then truncates to
// at most maxBytes without splitting a character.
void utf8Clean(String& s, size_t maxBytes);
