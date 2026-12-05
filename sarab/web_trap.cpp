// web_trap.cpp — port-80 trap that pretends to be a generic network camera.
//
// GET /         -> login page
// POST /login   -> log credentials, always "Invalid user name or password."
// anything else -> log method + URI, 404
//
// A "session" is consecutive hits from one IP. It ends after 20 s of silence
// or when a different IP shows up; interesting sessions become a report.
//
// Security: nothing the visitor sends is ever echoed into a response.

#include "web_trap.h"

#include <WebServer.h>

namespace {

const char SERVER_BANNER[] = "Boa/0.94.14rc21";

const uint32_t SESSION_IDLE_MS     = 20000;   // report after 20 s of silence
const uint32_t FIRST_HIT_COOLDOWN  = 300000;  // 🟡 at most once per 5 min per IP
const uint32_t LOGIN_ALERT_GAP_MS  = 30000;   // 🟠 at most once per 30 s per session
const uint16_t MIN_HITS_FOR_REPORT = 3;

const size_t FIELD_MAX  = 64;    // username / password cap
const size_t URI_MAX    = 128;   // path + query cap
const size_t UA_MAX     = 96;    // User-Agent cap
const size_t REPORT_MAX = 3000;  // whole report cap
const size_t LOG_MAX    = 2700;  // room left for the report header

const char DEVICE_NAME[] = "fake camera (web)";
const char ERR_TEXT[]    = "Invalid user name or password.";  // fixed, never user input

// Const data lives in flash on ESP32; no PROGMEM needed.
// %ERR% is replaced only with ERR_TEXT or an empty string.
const char LOGIN_PAGE[] = R"rawliteral(<!DOCTYPE html>
<html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Network Camera</title>
<style>
body{margin:0;font-family:Arial,Helvetica,sans-serif;background:#e9ecef;color:#333}
.top{background:#3a4652;color:#fff;padding:10px 18px;font-size:15px}
.box{width:300px;margin:70px auto;background:#fff;border:1px solid #c5ccd3;padding:22px 26px}
h2{margin:0 0 16px;font-size:17px;font-weight:normal}
label{display:block;font-size:13px;margin:10px 0 4px}
input[type=text],input[type=password]{width:100%;box-sizing:border-box;padding:6px;border:1px solid #aab3bc}
button{margin-top:16px;width:100%;padding:7px;background:#3a4652;color:#fff;border:0;cursor:pointer}
.err{color:#c0392b;font-size:13px;min-height:16px;margin-top:10px}
.ft{text-align:center;font-size:11px;color:#888}
</style></head><body>
<div class="top">Network Camera</div>
<div class="box">
<h2>Login</h2>
<form method="POST" action="/login">
<label for="u">User Name</label><input type="text" id="u" name="username" autocomplete="username">
<label for="p">Password</label><input type="password" id="p" name="password" autocomplete="current-password">
<button type="submit">Login</button>
<div class="err">%ERR%</div>
</form>
</div>
<div class="ft">Copyright &copy; Network Video Technology</div>
</body></html>
)rawliteral";

WebServer server(80);

struct Session {
  bool      active = false;
  IPAddress ip;
  uint32_t  start = 0;
  uint32_t  lastHit = 0;
  uint16_t  hits = 0;
  uint16_t  logins = 0;
  bool      loginAlerted = false;
  uint32_t  lastLoginAlert = 0;
  bool      truncated = false;
  String    log;
};

Session sess;

// Largest cut <= maxLen that doesn't split a UTF-8 character.
size_t utf8Cut(const String& s, size_t maxLen) {
  if (s.length() <= maxLen) return s.length();
  size_t n = maxLen;
  while (n > 0 && (static_cast<uint8_t>(s[n]) & 0xC0) == 0x80) n--;
  return n;
}

// Replace control bytes, cap length without splitting a UTF-8 character.
String clean(const String& in, size_t maxLen) {
  String out;
  size_t n = utf8Cut(in, maxLen);
  out.reserve(n + 3);
  for (size_t i = 0; i < n; i++) {
    uint8_t c = static_cast<uint8_t>(in[i]);
    out += (c < 0x20 || c == 0x7F) ? '?' : static_cast<char>(c);
  }
  if (in.length() > maxLen) out += "...";
  return out;
}

void sendPage(int code, const char* type, const String& body) {
  server.sendHeader("Server", SERVER_BANNER);
  server.send(code, type, body);
}

String loginPage(bool withError) {
  String page(LOGIN_PAGE);
  page.replace("%ERR%", withError ? ERR_TEXT : "");
  return page;
}

void appendLog(const String& line) {
  if (sess.truncated) return;
  if (sess.log.length() + line.length() + 1 > LOG_MAX) {
    sess.log += "...(truncated)\n";
    sess.truncated = true;
    return;
  }
  sess.log += line;
  sess.log += '\n';
}

void resetSession() {
  sess.active = false;
  sess.hits = 0;
  sess.logins = 0;
  sess.loginAlerted = false;
  sess.truncated = false;
  sess.log = "";  // keeps the reserved capacity
}

void flushSession() {
  if (!sess.active) return;
  if (sess.logins > 0 || sess.hits >= MIN_HITS_FOR_REPORT) {
    String r;
    r.reserve(REPORT_MAX);
    r += "الجهاز: "; r += DEVICE_NAME; r += '\n';
    r += "IP: "; r += sess.ip.toString(); r += '\n';
    r += "عدد الطلبات: "; r += sess.hits;
    r += " | محاولات الدخول: "; r += sess.logins; r += '\n';
    r += "المدة: "; r += (sess.lastHit - sess.start) / 1000; r += " ث\n";
    r += "----\n";
    r += sess.log;
    if (r.length() > REPORT_MAX) r = r.substring(0, utf8Cut(r, REPORT_MAX));
    queueReport(r);
  }
  resetSession();
}

// Register a hit from the current client; starts/rolls the session.
void touch() {
  IPAddress ip = server.client().remoteIP();
  uint32_t now = millis();

  if (sess.active && sess.ip != ip) flushSession();

  if (!sess.active) {
    sess.active = true;
    sess.ip = ip;
    sess.start = now;
    String ipStr = ip.toString();
    // "web:" prefix so the Telnet trap's cooldown for the same IP can't mute this one.
    if (cooldownOK("web:" + ipStr, FIRST_HIT_COOLDOWN)) {
      queueAlert("🟡 زائر جديد على الكاميرا الوهمية (ويب)\nIP: " + ipStr);
    }
    appendLog("UA: " + clean(server.header("User-Agent"), UA_MAX));
  }
  sess.lastHit = now;
  sess.hits++;
}

// Path plus query/body args (uri() drops them, and that's where payloads hide).
String fullUri() {
  String u = server.uri();
  for (int i = 0; i < server.args(); i++) {
    u += (i == 0) ? '?' : '&';
    u += server.argName(i);
    u += '=';
    u += server.arg(i);
    if (u.length() > URI_MAX) break;  // clean() caps it below
  }
  return clean(u, URI_MAX);
}

String stamp() {
  return "[+" + String((millis() - sess.start) / 1000) + "s] ";
}

String methodName() {
  switch (server.method()) {
    case HTTP_GET:     return "GET";
    case HTTP_POST:    return "POST";
    case HTTP_PUT:     return "PUT";
    case HTTP_DELETE:  return "DELETE";
    case HTTP_HEAD:    return "HEAD";
    case HTTP_OPTIONS: return "OPTIONS";
    case HTTP_PATCH:   return "PATCH";
    default:           return "OTHER";
  }
}

void handleRoot() {
  touch();
  String uri = fullUri();
  logEvent("web " + sess.ip.toString() + " GET " + uri);
  appendLog(stamp() + "GET " + uri);
  sendPage(200, "text/html", loginPage(false));
}

void handleLogin() {
  touch();
  String user = clean(server.arg("username"), FIELD_MAX);
  String pass = clean(server.arg("password"), FIELD_MAX);
  String ipStr = sess.ip.toString();
  sess.logins++;

  logEvent("web " + ipStr + " LOGIN user=" + user + " pass=" + pass);
  appendLog(stamp() + "POST /login  user=" + user + "  pass=" + pass);

  uint32_t now = millis();
  if (!sess.loginAlerted || now - sess.lastLoginAlert >= LOGIN_ALERT_GAP_MS) {
    sess.loginAlerted = true;
    sess.lastLoginAlert = now;
    queueAlert("🟠 محاولة دخول على الكاميرا الوهمية\nIP: " + ipStr +
               "\nالمستخدم: " + user + "\nكلمة المرور: " + pass);
  }
  sendPage(200, "text/html", loginPage(true));
}

void handleOther() {
  touch();
  String line = methodName() + " " + fullUri();
  logEvent("web " + sess.ip.toString() + " " + line);
  appendLog(stamp() + line + "  -> 404");
  sendPage(404, "text/html",
           "<html><head><title>404 Not Found</title></head><body>"
           "<h1>404 Not Found</h1><p>The requested URL was not found on this server.</p>"
           "</body></html>");
}

}  // namespace

void webSetup() {
  sess.log.reserve(LOG_MAX + 32);
  static const char* hdrs[] = {"User-Agent"};
  server.collectHeaders(hdrs, 1);
  server.on("/", HTTP_GET, handleRoot);
  server.on("/login", HTTP_POST, handleLogin);
  server.onNotFound(handleOther);
  server.begin();
}

void webLoop() {
  server.handleClient();  // known limit: may block ~5 s on a slow client
  if (sess.active && millis() - sess.lastHit > SESSION_IDLE_MS) flushSession();
}
