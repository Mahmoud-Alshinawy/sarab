// Sarab (سراب) — ESP32 honeypot disguised as an IP camera.
#include "config.h"
#include "events.h"
#include "net.h"

void setup() {
  Serial.begin(115200);
  delay(200);
  logEvent("Sarab booting as " CAM_HOSTNAME);
  netSetup();
  webSetup();
  telnetSetup();
}

void loop() {
  netLoop();
  webLoop();
  telnetLoop();
}
