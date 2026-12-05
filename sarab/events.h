#pragma once
#include <Arduino.h>
void queueAlert(const String& text);
void queueReport(const String& sessionLog);
bool cooldownOK(const String& ip, uint32_t ms);
void logEvent(const String& line);
void webSetup();    void webLoop();
void telnetSetup(); void telnetLoop(); bool telnetActive();
