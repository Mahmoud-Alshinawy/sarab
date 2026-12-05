// First-run setup: saved settings, "Sarab-Setup" captive portal, BOOT-button reset.
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>

#include "config.h"
#include "events.h"
#include "setup.h"
#include "setup_fonts.h"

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

// ---------- page (design: sarab-design-ref D-*/A-*; desktop first, phone <= 700px) ----------
// Head: doctype, one <style>, logo header. Each state appends its body, then PAGE_END.
const char HEAD_A[] =
  "<!DOCTYPE html><html lang=ar dir=rtl><head><meta charset=utf-8>"
  "<meta name=viewport content=\"width=device-width,initial-scale=1\">";
const char HEAD_B[] =
  "<title>سراب</title><style>"
  "@font-face{font-family:O;src:url(/f/o.woff2)format(\"woff2\");font-weight:300 500;font-display:swap}"
  "@font-face{font-family:A;src:url(/f/a.woff2)format(\"woff2\");font-weight:300 500;font-display:swap}"
  "*{box-sizing:border-box}"
  "body{margin:0;min-height:100vh;padding:28px 64px 24px;display:flex;flex-direction:column;"
  "font-family:O,A,sans-serif;color:#1D2A44;background:"
  "radial-gradient(520px 460px at 6% 34%,#D3DFF7,#D3DFF700),"
  "radial-gradient(640px 480px at 94% 0,#E0E8F9,#E0E8F900),"
  "radial-gradient(720px 560px at 86% 100%,#D8E2F7,#D8E2F700)#F6F8FC}"
  "a{color:#2F5BC4}a:hover{color:#1F4499}:focus-visible{outline:2px solid #2F5BC4;outline-offset:2px}"
  ".hd{display:flex;align-items:center;gap:10px}.hd b{font-size:26px;font-weight:500;color:#2F5BC4}"
  ".m{flex:1;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:22px}"
  ".st{list-style:none;margin:0;padding:0;display:flex;gap:8px}"
  ".st li{display:flex;align-items:center;gap:6px;height:34px;padding:0 16px;border:1px solid #D6DEEC;"
  "border-radius:999px;background:#FBFCFE;font-size:14px;color:#5B6780}"
  ".st .on{border-color:#BFD0F5;background:#E4ECFC;font-weight:500;color:#2F5BC4}"
  "h1{margin:0;font-size:46px;font-weight:300;line-height:1.3}.c{text-align:center}"
  ".s{font-size:17px;font-weight:300;color:#5B6780}.e{font-weight:300}"
  ".f{width:600px;max-width:100%;display:flex;flex-direction:column;gap:16px}"
  ".cd,.pc{background:#FCFDFF;border:1px solid #DCE3EF;border-radius:26px;padding:22px 24px;"
  "display:flex;flex-direction:column;gap:12px}"
  ".g{display:grid;grid-template-columns:1fr 1fr;gap:16px}.g>div{display:flex;flex-direction:column;gap:6px;min-width:0}"
  ".lr{display:flex;align-items:baseline;justify-content:space-between}"
  "label{font-size:15px;font-weight:500}label .e,.ft,.n,.pl,.rm,.ur,.q .e,.tm .e{font-size:13px;color:#5B6780}"
  ".rf{display:inline-flex;align-items:center;gap:4px;font-size:13px;text-decoration:none}"
  "select,input{width:100%;height:50px;font:inherit;font-size:16px;padding:0 14px;border:1px solid #8794AF;"
  "border-radius:14px;background:#F6F8FC;color:inherit}.bad{border:2px solid #A8342A}"
  ".bt{align-self:center;min-width:320px;min-height:56px;padding:0 12px 0 28px;border:0;border-radius:999px;"
  "background:#2F5BC4;color:#F7F9FE!important;font:inherit;display:flex;align-items:center;"
  "justify-content:space-between;gap:16px;cursor:pointer;text-decoration:none}.bt:active{background:#244A9E}"
  ".t{font-size:17px;font-weight:500}.t span{font-size:14px;font-weight:300}.ft{text-align:center}"
  ".al{width:600px;max-width:100%;display:flex;gap:12px;align-items:center;padding:14px 20px;"
  "border:1px solid #EDB8B2;border-radius:22px;background:#FCEEEC;color:#8E2A20}.al svg{flex:none}"
  ".al div{font-size:16px;font-weight:500;line-height:1.5}.al div div{font-size:13.5px;font-weight:300}"
  ".ts{display:flex;flex-direction:column;align-items:center;gap:34px;margin-bottom:40px}"
  ".ln{display:flex;flex-direction:column;align-items:center;gap:16px}.ln i{display:block;height:4px;border-radius:4px}"
  ".l1{width:110px;background:#9DB6EE}.l2{width:170px;background:#5E86DC;animation-delay:-.6s!important}"
  ".l3{width:230px;background:#2F5BC4}.w{animation:sh 1.2s linear infinite}"
  "@keyframes sh{0%,to{transform:translateX(-14px);opacity:.3}50%{transform:translateX(14px);opacity:1}}"
  ".rm{display:none;font-size:15px}@media(prefers-reduced-motion:reduce){.w{animation:none;opacity:.7}.rm{display:block}}"
  ".tm{font-size:17px}.tm .e{font-size:15px}.ok{display:inline-flex;align-items:center;gap:12px;font-size:40px}"
  ".ok~.s{font-size:16px}.pc{width:640px;max-width:100%;padding:22px 32px 24px;align-items:center}.pl{font-size:14px}"
  ".k{font-size:84px;letter-spacing:.14em;font-variant-numeric:tabular-nums;line-height:1}"
  ".hr{align-self:stretch;height:1px;background:#E6EBF4;margin:4px 0}.p1{text-align:center;font-size:15.5px;line-height:1.7}"
  ".p2{text-align:center;font-size:13.5px;font-weight:300;color:#5B6780}.mo{font-family:ui-monospace,monospace}"
  ".p1 .mo{color:#2F5BC4;font-weight:500}.q{font-size:14px}.ur{font-size:12px;text-align:center;user-select:all}.ph{display:none}"
  "@media(max-width:700px){"
  "body{padding:20px 20px 14px;gap:12px;background:"
  "radial-gradient(170px 170px at 6% 20%,#D3DFF7,#D3DFF700),radial-gradient(230px 200px at 96% 2%,#E0E8F9,#E0E8F900),"
  "radial-gradient(250px 230px at 88% 94%,#D8E2F7,#D8E2F700)#F6F8FC}"
  ".hd{gap:8px}.hd svg{width:26px}.hd b{font-size:22px}.m{justify-content:flex-start;align-items:stretch;gap:12px}"
  ".st{justify-content:center;gap:6px}.st li{height:30px;padding:0 12px;font-size:13px;gap:5px}.st svg{width:12px}"
  "h1{font-size:28px;line-height:1.35}.h{padding:6px 0 2px}.s{font-size:14px}.f,.al,.pc{width:auto}.f{gap:12px}"
  ".cd,.pc{border-radius:22px;padding:14px 16px;gap:6px}.g{display:flex;flex-direction:column;gap:6px}.g>div+div{margin-top:6px}"
  "label{font-size:14px}label .e{font-size:12px}.rf{min-height:32px}select,input{height:48px}"
  ".n,.ft{font-size:12.5px;line-height:1.5}.n .e,.ft .e,.tm .e,.q .e{display:block}.n .e{font-size:11.5px}"
  ".ft{margin-top:auto;font-size:12px}.ft .e{font-size:11px}"
  ".bt{align-self:stretch;min-width:0;min-height:54px;padding:0;justify-content:center;gap:10px}.bt svg{width:26px}"
  ".t{display:flex;flex-direction:column;align-items:center;line-height:1.3;font-size:16px}.t span{font-size:12px}"
  ".al{gap:10px;align-items:flex-start;padding:12px 14px;border-radius:18px}.al svg{width:18px;margin-top:3px}"
  ".al div{font-size:14px;line-height:1.55}.al div div{font-size:12px}"
  ".ts{flex:1;justify-content:center;gap:28px;padding-bottom:40px;margin:0}.ln{gap:12px}.ln i{height:3px}"
  ".l1{width:70px}.l2{width:110px}.l3{width:150px}.ts h1{line-height:1.4}.tm{font-size:15px;line-height:1.6}.rm{font-size:14px}"
  ".ok{font-size:16px;font-weight:500;color:#1C7048;gap:6px}.ok svg{width:18px}.ok~.s{font-size:13px}"
  ".pc{padding:14px 16px 16px;align-items:stretch;gap:8px}.pl{text-align:center}"
  ".k{font-size:54px;letter-spacing:.12em;line-height:1.05;text-align:center}.hr{margin:0}"
  ".p1{text-align:start;font-size:13.5px;line-height:1.65}.p2{text-align:left;font-size:12px;line-height:1.45}"
  ".q{font-size:13px;line-height:1.5;text-align:center}.q .e{font-size:11.5px}.ur{margin-top:auto;font-size:10.5px;word-break:break-all}"
  ".dk{display:none!important}.ph{display:inline}}"
  "</style></head><body><div class=hd>"
  "<svg width=32 height=32 viewBox=\"0 0 32 32\" fill=none stroke=#2F5BC4 stroke-width=2.4 stroke-linecap=round aria-hidden=true>"
  "<path d=\"M4 25h24M6 19c2.4-2.4 4.6-2.4 7 0s4.6 2.4 7 0 4.6-2.4 6-1M9 13c2-2 3.6-2 5.5 0s3.6 2 5.5 0\"></path></svg>"
  "<b>سراب</b></div><main class=m>";
const char PAGE_END[] = "</body></html>";

const char ARROW[] =
  "<svg width=30 height=30 viewBox=\"0 0 26 26\" fill=none aria-hidden=true><circle cx=13 cy=13 r=13 fill=#F7F9FE></circle>"
  "<path d=\"M17 13H9m3.5-3.5L9 13l3.5 3.5\" stroke=#2F5BC4 stroke-width=1.8 stroke-linecap=round stroke-linejoin=round></path></svg>";
const char CHECK[] =
  "<svg width=13 height=13 viewBox=\"0 0 16 16\" fill=none stroke=#5B6780 stroke-width=2 aria-hidden=true>"
  "<path d=\"M3 8.5l3 3 7-7\"></path></svg>";
const char LINES[] =
  "<div class=ln aria-hidden=true><i class=\"l1 w\"></i><i class=\"l2 w\"></i><i class=l3></i></div>";

// Setup steps: 0 = network, 1 = test, 2 = Telegram. Done steps get a check mark.
void addSteps(String& b, int cur) {
  static const char* const NUM[]  = {"١", "٢", "٣"};
  static const char* const NAME[] = {"الشبكة", "الاختبار", "تيليجرام"};
  b += "<ol class=st aria-label=\"خطوات الإعداد\">";
  for (int i = 0; i < 3; i++) {
    if (i < cur)       { b += "<li>"; b += CHECK; }
    else if (i == cur) { b += "<li class=on aria-current=step>"; b += NUM[i]; b += ' '; }
    else               { b += "<li>"; b += NUM[i]; b += ' '; }
    b += NAME[i];
    b += "</li>";
  }
  b += "</ol>";
}

void sendPage(const String& body, int refreshSec = 0) {
  String h;
  h.reserve(sizeof(HEAD_A) + sizeof(HEAD_B) + body.length() + 64);
  h += HEAD_A;
  if (refreshSec > 0) { h += "<meta http-equiv=refresh content=\""; h += String(refreshSec); h += ";url=/\">"; }
  h += HEAD_B;
  h += body;
  h += PAGE_END;
  web.send(200, "text/html; charset=utf-8", h);
}

void redirectHome() {
  web.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
  web.send(302, "text/plain", "");
}

// Scan still running: no design state for this, so reuse the Testing layout.
String bodyScanning() {
  String b;
  b.reserve(900);
  addSteps(b, 0);
  b += "<div class=\"c ts\" role=status aria-live=polite>";
  b += LINES;
  b += "<div><h1>جارٍ البحث عن الشبكات…</h1><div class=s dir=ltr>Scanning for networks…</div></div></div></main>";
  return b;
}

// Idle and Failed share the form; Failed adds the alert, drops the title and re-selects the tried network.
String bodyForm(bool failed, int n) {
  String b;
  b.reserve(2200 + n * 64);
  addSteps(b, 0);
  if (failed)
    b += "<div class=al role=alert aria-live=polite>"
         "<svg width=22 height=22 viewBox=\"0 0 20 20\" fill=none stroke=#A8342A stroke-width=2 aria-hidden=true>"
         "<circle cx=10 cy=10 r=8></circle><path d=\"M10 5.5v5.5M10 14v.5\"></path></svg>"
         "<div>تعذّر الاتصال. تأكد من كلمة المرور وأن الشبكة <bdi>2.4 GHz</bdi>."
         "<div dir=ltr>Couldn't connect. Check the password and that the network is 2.4 GHz.</div></div></div>";
  else
    b += "<div class=\"c h\"><h1>وصّل سراب بشبكتك</h1><div class=s dir=ltr>Connect Sarab to your Wi-Fi</div></div>";
  b += "<form class=f method=POST action=/save><div class=cd><div class=g><div><div class=lr>"
       "<label for=ssid>الشبكة <span class=e dir=ltr>Wi-Fi network</span></label>"
       "<a class=rf href=/scan><svg width=14 height=14 viewBox=\"0 0 16 16\" fill=none stroke=#2F5BC4 stroke-width=1.5 "
       "stroke-linecap=round aria-hidden=true><path d=\"M13 8a5 5 0 1 1-1.5-3.6M13 2.5v2.5h-2.5\"></path></svg>"
       "تحديث<span class=ph> القائمة</span></a></div><select id=ssid name=ssid>";
  int shown = 0;
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (s.length() == 0) continue;
    bool dup = false;
    for (int j = 0; j < i; j++) if (WiFi.SSID(j) == s) { dup = true; break; }
    if (dup) continue;
    String e = esc(s);
    b += "<option value=\""; b += e; b += '"';
    if (failed && s == trySsid) b += " selected";
    b += '>'; b += e;
    if (WiFi.encryptionType(i) != WIFI_AUTH_OPEN) b += " (محمية)";
    b += "</option>";
    shown++;
  }
  if (shown == 0) b += "<option value=\"\" disabled>لا توجد شبكات — No networks found</option>";
  b += "</select></div><div><label for=pass>كلمة المرور <span class=e dir=ltr>Password</span></label>"
       "<input id=pass name=pass type=password maxlength=63 autocomplete=off";
  if (failed) b += " class=bad autofocus aria-invalid=true";
  b += "></div></div><div class=n>تُحفظ كلمة المرور على هذا الجهاز فقط ولا تُرسل إلى أي جهة. "
       "<span class=\"e dk\" dir=ltr>The password is stored only on this device and is never sent anywhere.</span>"
       "<span class=\"e ph\" dir=ltr>Stored only on this device, never sent anywhere.</span></div></div>"
       "<button class=bt type=submit><span class=t>وصّل سراب <span dir=ltr>Connect Sarab</span></span>";
  b += ARROW;
  b += "</button></form></main><div class=ft>لإعادة الإعداد لاحقاً: اضغط زر BOOT لمدة 3 ثوانٍ. "
       "<span class=e dir=ltr>To set up again later: hold BOOT for 3 seconds.</span></div>";
  return b;
}

String bodyTesting() {
  String e = esc(trySsid);
  String b;
  b.reserve(1100 + 2 * e.length());
  addSteps(b, 1);
  b += "<div class=\"c ts\" role=status aria-live=polite>";
  b += LINES;
  b += "<div><h1>جارٍ الاتصال بـ <bdi>"; b += e;
  b += "</bdi></h1><div class=s dir=ltr>Connecting to "; b += e;
  b += "</div></div><div class=tm>قد يستغرق هذا حتى 15 ثانية. "
       "<span class=e dir=ltr>This can take up to 15 seconds.</span></div>"
       "<div class=rm>جارٍ الاختبار…</div></div></main>";
  return b;
}

String bodyDone() {
  String link = String("https://t.me/") + TG_BOT_USERNAME + "?start=" + pairCode;
  String b;
  b.reserve(2000 + 2 * link.length());
  addSteps(b, 2);
  b += "<div class=c role=status><h1 class=ok>"
       "<svg width=30 height=30 viewBox=\"0 0 20 20\" fill=none stroke=#1C7048 stroke-width=1.8 aria-hidden=true>"
       "<circle cx=10 cy=10 r=8></circle><path d=\"M6 10.5l2.6 2.6L14 7.6\"></path></svg>تم الاتصال بالشبكة</h1>"
       "<div class=s dir=ltr>Connected to Wi-Fi.<span class=dk> Last step: link Telegram.</span></div></div>"
       "<div class=pc><div class=pl>رمز الربط <span class=e dir=ltr>Pairing code</span></div><div class=k dir=ltr>";
  b += pairCode;
  b += "</div><div class=hr></div><div class=p1>إن لم يفتح تيليجرام الآن: صوّر هذه الشاشة، "
       "ثم ارجع إلى شبكتك المعتادة وأرسل للبوت: <bdi class=mo>/start ";
  b += pairCode;
  b += "</bdi></div><div class=p2 dir=ltr>If Telegram doesn't open now: take a screenshot, reconnect to your usual "
       "Wi-Fi, and send the bot: /start ";
  b += pairCode;
  b += "</div></div><a class=bt href=\""; b += link;
  b += "\"><span class=t>افتح تيليجرام واربط سراب <span dir=ltr>Open Telegram and link Sarab</span></span>";
  b += ARROW;
  b += "</a><div class=q>سيُعاد تشغيل سراب خلال 20 ثانية وستختفي هذه الصفحة. "
       "<span class=e dir=ltr>Sarab restarts in 20 seconds and this page will close.</span></div></main>"
       "<div class=\"ur mo\" dir=ltr>";
  b += link;
  b += "</div>";
  return b;
}

void handleRoot() {
  switch (state) {
    case St::Idle:
    case St::Failed: {
      int n = WiFi.scanComplete();
      if (n == WIFI_SCAN_RUNNING) sendPage(bodyScanning(), 3);
      else sendPage(bodyForm(state == St::Failed, n));
      break;
    }
    case St::Testing: sendPage(bodyTesting(), 2); break;
    case St::Done:    sendPage(bodyDone());       break;
  }
}

// Embedded subset fonts (setup_fonts.h), cached by the phone for a day.
void sendFont(const uint8_t* data, size_t len) {
  web.sendHeader("Cache-Control", "max-age=86400");
  web.send_P(200, "font/woff2", (PGM_P)data, len);
}
void handleFontO() { sendFont(FONT_O, sizeof(FONT_O)); }
void handleFontA() { sendFont(FONT_A, sizeof(FONT_A)); }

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
  web.on("/f/o.woff2", HTTP_GET, handleFontO);
  web.on("/f/a.woff2", HTTP_GET, handleFontA);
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
