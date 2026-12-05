// Sarab (سراب) — ESP32 honeypot disguised as an IP camera.
#include "config.h"
#include "events.h"
#include "net.h"
#include "setup.h"

static bool setupMode = false;
static bool trapsStarted = false;

// Traps run only once a Telegram chat is linked.
static void startTrapsIfPaired() {
  if (trapsStarted || !netPaired()) return;
  trapsStarted = true;
  webSetup();
  telnetSetup();
  logEvent("traps started on ports 80 and 23");
}

void setup() {
  Serial.begin(115200);
  delay(200);
  logEvent("Sarab booting as " CAM_HOSTNAME);
  if (settingGet("ssid").length() == 0) {         // first run: no Wi-Fi saved
    setupMode = true;
    setupModeBegin();
    return;
  }
  netSetup();
  startTrapsIfPaired();
}

void loop() {
  resetButtonLoop();
  if (setupMode) { setupModeLoop(); return; }
  netLoop();
  startTrapsIfPaired();
  if (trapsStarted) {
    webLoop();
    telnetLoop();
  }
}
