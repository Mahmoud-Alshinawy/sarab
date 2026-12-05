// First-run setup: saved settings, "Sarab-Setup" captive portal, BOOT-button reset.
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>

#include "config.h"
#include "events.h"
#include "setup.h"

// ---------- settings ----------
static const char* PREFS_NS = "sarab";

String settingGet(const char* key) {
  Preferences p;
  if (!p.begin(PREFS_NS, false)) return String();
  String v = p.isKey(key) ? p.getString(key, "") : String();
  p.end();
  return v;
}

void settingPut(const char* key, const String& value) {
  Preferences p;
  if (!p.begin(PREFS_NS, false)) return;
  p.putString(key, value);
  p.end();
}

void settingsClear() {
  Preferences p;
  if (!p.begin(PREFS_NS, false)) return;
  p.clear();
  p.end();
}

// ---------- reset button ----------
void resetButtonLoop() {
  static bool inited = false, held = false;
  static uint32_t downAt = 0;
  if (!inited) { pinMode(0, INPUT_PULLUP); inited = true; }
  if (digitalRead(0) == LOW) {
    if (!held) { held = true; downAt = millis(); }
    else if (millis() - downAt >= 3000) {
      settingsClear();
      logEvent("BOOT held 3 s: settings cleared, restarting into setup mode");
      delay(200);
      ESP.restart();
    }
  } else {
    held = false;
  }
}

// ---------- setup mode ----------
namespace {

const char*    AP_NAME          = "Sarab-Setup";
const uint32_t TEST_LIMIT_MS    = 15000;
const uint32_t RESTART_AFTER_MS = 20000;

WebServer web(80);
DNSServer dns;

enum class St { Idle, Testing, Failed, Done };
St state = St::Idle;
uint32_t stateAt = 0;
String trySsid, tryPass, pairCode;

String esc(const String& s) {
  String o;
  o.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    switch (c) {
      case '&': o += "&amp;"; break;
      case '<': o += "&lt;"; break;
      case '>': o += "&gt;"; break;
      case '"': o += "&quot;"; break;
      case '\'': o += "&#39;"; break;
      default: o += c;
    }
  }
  return o;
}

void sendPage(const String& body, int refreshSec = 0) {
  String h;
  h.reserve(body.length() + 900);
  h += "<!DOCTYPE html><html lang='ar' dir='rtl'><head><meta charset='utf-8'>"
       "<meta name='viewport' content='width=device-width,initial-scale=1'>";
  if (refreshSec > 0) h += "<meta http-equiv='refresh' content='" + String(refreshSec) + ";url=/'>";
  h += "<title>Sarab Setup</title><style>"
       "body{font-family:system-ui,sans-serif;background:#f4f5f7;margin:0;padding:16px;color:#222}"
       ".c{max-width:420px;margin:auto;background:#fff;border-radius:12px;padding:20px;box-shadow:0 1px 4px #0002}"
       "h1{font-size:22px;margin:0 0 4px}.en{color:#666;font-size:14px;direction:ltr;text-align:left}"
       "label{display:block;margin:14px 0 4px;font-weight:600}"
       "select,input{width:100%;box-sizing:border-box;padding:12px;font-size:16px;border:1px solid #ccc;border-radius:8px}"
       "button,.b{display:block;width:100%;box-sizing:border-box;margin-top:18px;padding:14px;font-size:17px;"
       "border:0;border-radius:8px;background:#1565c0;color:#fff;text-align:center;text-decoration:none}"
       ".tg{background:#229ed9}.err{background:#fdecea;color:#b71c1c;padding:10px;border-radius:8px;margin-top:12px}"
       ".ok{background:#e8f5e9;color:#1b5e20;padding:10px;border-radius:8px;margin-top:12px}"
       "a.s{display:block;margin-top:10px;font-size:14px}code{direction:ltr;display:inline-block}"
       "</style></head><body><div class='c'><h1>🛡️ سراب</h1><p class='en'>Sarab setup</p>";
  h += body;
  h += "</div></body></html>";
  web.send(200, "text/html; charset=utf-8", h);
}

void redirectHome() {
  web.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
  web.send(302, "text/plain", "");
}

void pageForm(bool wrongPass) {
  String b;
  if (wrongPass)
    b += "<div class='err'>كلمة المرور خاطئة أو الشبكة غير متاحة.<div class='en'>Wrong password or network unreachable.</div></div>";

  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) {
    b += "<p>جارٍ البحث عن الشبكات…</p><p class='en'>Scanning for networks…</p>";
    sendPage(b, 3);
    return;
  }

  b += "<form method='POST' action='/save'>"
       "<label>شبكة الواي فاي <span class='en'>Wi-Fi network</span></label><select name='ssid'>";
  int shown = 0;
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (s.length() == 0) continue;
    bool dup = false;
    for (int j = 0; j < i; j++) if (WiFi.SSID(j) == s) { dup = true; break; }
    if (dup) continue;
    String e = esc(s);
    b += "<option value=\"" + e + "\">" + e + (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "" : " 🔒") + "</option>";
    shown++;
  }
  b += "</select>";
  if (shown == 0) b += "<p>لم يتم العثور على شبكات. <span class='en'>No networks found.</span></p>";
  b += "<label>كلمة المرور <span class='en'>Password</span></label>"
       "<input type='password' name='pass' maxlength='63' autocomplete='off'>"
       "<button type='submit'>حفظ — Save</button></form>"
       "<a class='s' href='/scan'>🔄 تحديث القائمة — Refresh list</a>";
  sendPage(b);
}

void pageTesting() {
  sendPage("<p>جارٍ الاتصال بـ <b>" + esc(trySsid) + "</b>… انتظر حتى 15 ثانية.</p>"
           "<p class='en'>Connecting… this takes up to 15 seconds.</p>", 2);
}

void pageDone() {
  String link = String("https://t.me/") + TG_BOT_USERNAME + "?start=" + pairCode;
  sendPage("<div class='ok'>تم الاتصال بالشبكة ✅<div class='en'>Connected to Wi-Fi.</div></div>"
           "<p>الخطوة الأخيرة: اربط تيليجرام لتصلك التنبيهات.</p>"
           "<p class='en'>Last step: link Telegram to receive alerts.</p>"
           "<a class='b tg' href='" + link + "'>ربط تيليجرام — Link Telegram</a>"
           "<p>ثم اضغط <b>Start</b> في تيليجرام.</p><p class='en'>Then press <b>Start</b> in Telegram.</p>"
           "<p style='font-size:13px;color:#666'>سيُعاد تشغيل الجهاز خلال 20 ثانية. إن لم يفتح الرابط، افتحه لاحقاً من شبكتك:"
           "<br><code>" + link + "</code></p>");
}

void handleRoot() {
  switch (state) {
    case St::Idle:    pageForm(false); break;
    case St::Failed:  pageForm(true);  break;
    case St::Testing: pageTesting();   break;
    case St::Done:    pageDone();      break;
  }
}

void handleScan() {
  if ((state == St::Idle || state == St::Failed) && WiFi.scanComplete() != WIFI_SCAN_RUNNING) {
    WiFi.scanDelete();
    WiFi.scanNetworks(true);
  }
  redirectHome();
}

void handleSave() {
  if (state == St::Testing || state == St::Done) { redirectHome(); return; }
  trySsid = web.arg("ssid");
  tryPass = web.arg("pass");
  size_t pl = tryPass.length();
  if (trySsid.length() == 0 || trySsid.length() > 32 || (pl > 0 && pl < 8) || pl > 63) {
    state = St::Failed;
    redirectHome();
    return;
  }
  logEvent("setup: testing Wi-Fi " + trySsid);
  WiFi.disconnect(false, false);
  WiFi.begin(trySsid.c_str(), tryPass.c_str());
  state = St::Testing;
  stateAt = millis();
  redirectHome();
}

}  // namespace

void setupModeBegin() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.setAutoReconnect(false);
  WiFi.softAP(AP_NAME);
  delay(100);
  IPAddress ip = WiFi.softAPIP();
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", ip);
  WiFi.scanNetworks(true);                        // async: page shows "scanning" meanwhile

  web.on("/", HTTP_GET, handleRoot);
  web.on("/save", HTTP_POST, handleSave);
  web.on("/scan", HTTP_GET, handleScan);
  web.onNotFound(redirectHome);                   // captive-portal probes land on the form
  web.begin();
  logEvent("setup mode: AP " + String(AP_NAME) + " at " + ip.toString());
}

void setupModeLoop() {
  dns.processNextRequest();
  web.handleClient();

  uint32_t now = millis();
  if (state == St::Testing) {
    wl_status_t st = WiFi.status();
    if (st == WL_CONNECTED) {
      pairCode = String(100000 + esp_random() % 900000);
      settingPut("ssid", trySsid);
      settingPut("pass", tryPass);
      settingPut("pair_code", pairCode);
      tryPass = String();
      state = St::Done;
      stateAt = now;
      logEvent("setup: Wi-Fi OK, settings saved; restarting in 20 s");
    } else if (now - stateAt > TEST_LIMIT_MS ||
               (st == WL_CONNECT_FAILED && now - stateAt > 3000)) {
      WiFi.disconnect(false, false);
      tryPass = String();
      state = St::Failed;
      logEvent("setup: Wi-Fi test failed for " + trySsid);
    }
  } else if (state == St::Done && now - stateAt > RESTART_AFTER_MS) {
    logEvent("setup: restarting into normal mode");
    delay(200);
    ESP.restart();
  }
}
