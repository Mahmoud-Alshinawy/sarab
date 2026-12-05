// Telnet trap: fake IP-camera login + BusyBox shell on port 23.
// Nothing typed here is ever executed; respondChain() is the only source of shell output.
#include <Arduino.h>
#include <WiFi.h>
#include <string>

#include "telnet_trap.h"
#include "responder.h"

namespace {

constexpr uint16_t kPort = 23;
constexpr uint32_t kIdleMs = 45000;  // short: one silent bot must not hold the only session
constexpr uint32_t kProxyWaitMs = 300;     // how long to wait for a HAProxy PROXY v1 header
constexpr size_t kMaxProxyLine = 107;      // PROXY v1 max line length, incl. \r\n
constexpr uint32_t kYellowGlobalMs = 60000;  // at most one Telnet 🟡 per minute overall
constexpr uint32_t kDropLogMs = 10000;       // "extra client dropped" log rate
constexpr uint16_t kMaxCommands = 80;
constexpr size_t kMaxLine = 300;
constexpr size_t kMaxReadPerLoop = 512;
constexpr size_t kMaxReport = 3000;
constexpr uint32_t kConnectCooldownMs = 300000;
constexpr uint32_t kRepeatAlertMs = 300000;
constexpr uint32_t kReportCooldownMs = 30UL * 60 * 1000;  // internet IPs: one report per 30 min
constexpr uint8_t kAcceptOnTry = 3;
constexpr unsigned kMaxCredField = 64;
constexpr unsigned kMaxAlertCmd = 200;

// Telnet protocol bytes.
constexpr uint8_t IAC = 255, DONT = 254, DO = 253, WONT = 252, WILL = 251, SB = 250, SE = 240;
constexpr uint8_t OPT_ECHO = 1, OPT_SGA = 3;

const char kBanner[] =
    "BusyBox v1.19.4 (2019-03-12 10:38:51 CST) built-in shell (ash)\r\n"  // must match responder's `busybox`
    "Enter 'help' for a list of built-in commands.\r\n\r\n";
const char kPrompt[] = "# ";
const char kLoginPrompt[] = "ipcam login: ";
const char kPasswordPrompt[] = "Password: ";

enum class Phase { Proxy, Login, Password, Shell };
enum class Tn { Data, Iac, Opt, Sb, SbIac };  // IAC filter state
enum class Severity { Low, Medium, High };

struct Session {
  WiFiClient client;
  bool open = false;
  bool ending = false;
  String ip;
  Phase phase = Phase::Login;
  Tn tn = Tn::Data;
  bool lastWasCR = false;
  String line;
  String user;
  uint8_t tries = 0;
  uint16_t commandCount = 0;
  uint32_t startMs = 0;
  uint32_t lastInputMs = 0;
  bool gotInput = false;
  bool loginAlerted = false;
  bool riskAlerted = false;
  Severity severity = Severity::Low;
  String creds;
  String commands;
  bool commandsTruncated = false;
  uint16_t realCommands = 0;  // commands other than exit/logout/quit/empty
  FakeShell shell;
  String out;  // pending output, flushed once per loop
  uint8_t proxyBuf[kMaxProxyLine];  // raw bytes seen while waiting for a PROXY header
  size_t proxyLen = 0;
};

WiFiServer server(kPort);
Session s;

// Repeat-alert suppression for 🟠/🔴 (🟡 uses cooldownOK).
String lastLoginAlertIp;
String lastRiskAlertIp;
uint32_t lastLoginAlertMs = 0;
uint32_t lastRiskAlertMs = 0;
bool loginAlertSent = false;
bool riskAlertSent = false;

// Global 🟡 limit, and rate-limited logging of dropped extra clients.
uint32_t lastYellowMs = 0;
bool yellowSent = false;
uint32_t lastDropLogMs = 0;
bool dropLogged = false;
uint32_t droppedSinceLog = 0;

bool recentlyAlerted(bool sent, const String& lastIp, uint32_t lastMs) {
  return sent && s.ip == lastIp && millis() - lastMs < kRepeatAlertMs;
}

std::string toStd(const String& v) { return std::string(v.c_str(), v.length()); }

String clip(const String& v, unsigned maxLen) {
  return v.length() <= maxLen ? v : v.substring(0, maxLen) + "...";
}

const char* severityName(Severity v) {
  switch (v) {
    case Severity::High: return "HIGH";
    case Severity::Medium: return "MEDIUM";
    default: return "LOW";
  }
}

void bumpSeverity(Severity v) {
  if (static_cast<int>(v) > static_cast<int>(s.severity)) s.severity = v;
}

void flush() {
  if (s.out.length() && s.client.connected()) {
    s.client.write(reinterpret_cast<const uint8_t*>(s.out.c_str()), s.out.length());
  }
  s.out = "";
}

// Append responder output, normalising bare \n to \r\n and ending on a new line.
void appendShellOutput(const std::string& text) {
  char prev = 0;
  for (char c : text) {
    if (c == '\n' && prev != '\r') s.out += '\r';
    s.out += c;
    prev = c;
  }
  if (!text.empty() && text.back() != '\n') s.out += "\r\n";
}

// RFC 1918 + loopback (IPv4, or IPv4-mapped IPv6). Anything else counts as internet.
bool isPrivateIp(const String& ip) {
  const char* p = ip.c_str();
  if (strncmp(p, "::ffff:", 7) == 0) p += 7;
  unsigned a, b, c, d;
  char extra;
  if (sscanf(p, "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) != 4) return false;
  if (a > 255 || b > 255 || c > 255 || d > 255) return false;
  return a == 10 || a == 127 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168);
}

String trimmed(const String& v) {
  String t = v;
  t.trim();
  return t;
}

bool isExit(const String& cmd) {
  return cmd == "exit" || cmd == "logout" || cmd.startsWith("exit ") || cmd.startsWith("logout ");
}

void recordCommand(const String& cmd) {
  if (s.commandsTruncated) return;
  if (s.commands.length() + cmd.length() + 3 > kMaxReport) {
    s.commandsTruncated = true;
    return;
  }
  s.commands += "$ ";
  s.commands += cmd;
  s.commands += '\n';
}

String buildReport() {
  String head;
  head.reserve(512);
  head += "Telnet session\n";
  head += "Device: fake camera (Telnet)\n";
  head += "IP: " + s.ip + "\n";
  head += "Duration: " + String((millis() - s.startMs) / 1000) + " s\n";
  head += "Credentials tried:\n";
  head += s.creds.length() ? s.creds : String("  (none)\n");
  head += "Commands (" + String(s.commandCount) + "):\n";

  String tail = String("Severity hint: ") + severityName(s.severity) + "\n";
  const char kCut[] = "... [truncated]\n";

  String body = s.commands.length() ? s.commands : String("  (none)\n");
  if (s.commandsTruncated) body += kCut;

  int budget = (int)kMaxReport - (int)head.length() - (int)tail.length();
  if (budget < 0) budget = 0;
  if ((int)body.length() > budget) {
    int keep = budget - (int)strlen(kCut);
    body = keep > 0 ? body.substring(0, keep) + kCut : String();
  }

  String r;
  r.reserve(kMaxReport + 16);
  r += head;
  r += body;
  r += tail;
  if (r.length() > kMaxReport) r = r.substring(0, kMaxReport);
  return r;
}

void endSession() {
  if (!s.open) return;
  flush();
  s.client.stop();
  if (s.phase == Phase::Proxy) {
    logEvent("[telnet] " + s.ip + " closed before login prompt");
  } else {
    logEvent("[telnet] " + s.ip + " session closed (" + String(s.commandCount) + " cmds)");
  }
  if (s.gotInput) {
    // LAN sources always report (an infected office PC must never be throttled).
    // Internet sources need a real command and get at most one report per IP per 30 min;
    // the command check comes first so login-only sessions don't use up the cooldown slot.
    if (isPrivateIp(s.ip) ||
        (s.realCommands > 0 && cooldownOK("rep:" + s.ip, kReportCooldownMs))) {
      queueReport(buildReport());
    } else {
      logEvent("[telnet] " + s.ip + " report skipped (throttled)");
    }
  }
  s.open = false;
  s.shell = FakeShell();
  s.line = "";
  s.out = "";
  s.creds = "";
  s.commands = "";
}

void startSession(WiFiClient& c) {
  s.client = c;
  s.client.setNoDelay(true);
  s.open = true;
  s.ending = false;
  s.ip = c.remoteIP().toString();
  s.phase = Phase::Login;
  s.tn = Tn::Data;
  s.lastWasCR = false;
  s.line = "";
  s.user = "";
  s.tries = 0;
  s.commandCount = 0;
  s.startMs = s.lastInputMs = millis();
  s.gotInput = false;
  s.loginAlerted = false;
  s.riskAlerted = false;
  s.severity = Severity::Low;
  s.creds = "";
  s.commands = "";
  s.commandsTruncated = false;
  s.realCommands = 0;
  s.shell = FakeShell();
  s.out = "";
  s.proxyLen = 0;
  // Nothing is sent yet: first give HAProxy's PROXY header a chance (see pollProxyHeader).
  s.phase = Phase::Proxy;
}

// The real start of a session, once s.ip is final (socket peer or PROXY source).
void beginInteractive() {
  s.phase = Phase::Login;
  s.lastInputMs = millis();
  logEvent("[telnet] connect from " + s.ip);

  // 🟡 flood control: at most one per kYellowGlobalMs overall, plus the per-IP cooldown.
  // The global check comes first so a suppressed IP doesn't burn its cooldown slot.
  bool globalOk = !yellowSent || millis() - lastYellowMs >= kYellowGlobalMs;
  if (globalOk && cooldownOK("tn:" + s.ip, kConnectCooldownMs)) {  // own key: not the web trap's slot
    queueAlert("🟡 اتصال Telnet بالكاميرا الوهمية من " + s.ip);
    lastYellowMs = millis();
    yellowSent = true;
  }

  const uint8_t nego[] = {IAC, WILL, OPT_ECHO, IAC, WILL, OPT_SGA};
  s.client.write(nego, sizeof(nego));
  s.out += kLoginPrompt;
}

void handleLogin(const String& line) {
  if (!trimmed(line).length()) {  // bare Enter: ask again, like real login
    s.out += kLoginPrompt;
    return;
  }
  s.user = line;
  s.phase = Phase::Password;
  s.out += kPasswordPrompt;
}

void handlePassword(const String& pass) {
  s.tries++;
  bool ok = isWeakPassword(toStd(pass)) || s.tries >= kAcceptOnTry;

  s.creds += "  " + String(s.tries) + ". " + clip(s.user, kMaxCredField) + " / " +
             clip(pass, kMaxCredField) + (ok ? " (accepted)\n" : " (rejected)\n");
  logEvent("[telnet] " + s.ip + " login " + s.user + " / " + pass + (ok ? " ok" : " fail"));

  if (!s.loginAlerted) {
    s.loginAlerted = true;
    if (!recentlyAlerted(loginAlertSent, lastLoginAlertIp, lastLoginAlertMs)) {
      queueAlert("🟠 محاولة دخول Telnet من " + s.ip + "\nالمستخدم: " + clip(s.user, kMaxCredField) +
                 "\nكلمة المرور: " + clip(pass, kMaxCredField));
      lastLoginAlertIp = s.ip;
      lastLoginAlertMs = millis();
      loginAlertSent = true;
    }
  }

  if (ok) {
    bumpSeverity(Severity::Medium);
    s.phase = Phase::Shell;
    s.out += kBanner;
    s.out += kPrompt;
  } else {
    s.phase = Phase::Login;
    s.out += "Login incorrect\r\n";  // handleLine already echoed the newline
    s.out += kLoginPrompt;
  }
}

void handleCommand(const String& raw) {
  String cmd = trimmed(raw);
  if (!cmd.length()) {
    s.out += kPrompt;
    return;
  }

  s.commandCount++;
  bumpSeverity(Severity::Medium);
  recordCommand(cmd);
  logEvent("[telnet] " + s.ip + " $ " + cmd);

  if (isExit(cmd)) {
    s.ending = true;
    return;
  }
  if (cmd != "quit") s.realCommands++;  // drives report throttling only

  std::string cmdStd = toStd(cmd);
  if (isHighRisk(cmdStd)) {
    bumpSeverity(Severity::High);
    if (!s.riskAlerted) {
      s.riskAlerted = true;
      if (!recentlyAlerted(riskAlertSent, lastRiskAlertIp, lastRiskAlertMs)) {
        queueAlert("🔴 أمر خطير عبر Telnet من " + s.ip + "\nالأمر: " + clip(cmd, kMaxAlertCmd));
        lastRiskAlertIp = s.ip;
        lastRiskAlertMs = millis();
        riskAlertSent = true;
      }
    }
  }

  appendShellOutput(respondChain(s.shell, cmdStd));

  if (s.commandCount >= kMaxCommands) {
    s.ending = true;
    return;
  }
  s.out += kPrompt;
}

void handleLine() {
  String line = s.line;
  s.line = "";
  s.out += "\r\n";  // we own the echo, so we also echo the newline
  switch (s.phase) {
    case Phase::Login: handleLogin(line); break;
    case Phase::Password: handlePassword(line); break;
    case Phase::Shell: handleCommand(line); break;
    case Phase::Proxy: break;  // never reached: no line editing before the header phase ends
  }
}

// Remove the last UTF-8 character from the line buffer; returns false if empty.
bool popChar() {
  int n = s.line.length();
  if (n == 0) return false;
  int i = n - 1;
  while (i > 0 && (static_cast<uint8_t>(s.line[i]) & 0xC0) == 0x80) i--;
  s.line.remove(i);
  return true;
}

// One data byte (already stripped of Telnet commands).
void handleDataByte(uint8_t b) {
  bool afterCR = s.lastWasCR;
  s.lastWasCR = false;

  if (b == '\r') {
    s.lastWasCR = true;
    handleLine();
    return;
  }
  if (b == '\n' || b == 0) {
    if (!afterCR && b == '\n') handleLine();  // bare \n ends a line; \r\n / \r\0 already did
    return;
  }
  if (b == 8 || b == 127) {
    if (popChar() && s.phase != Phase::Password) s.out += "\b \b";
    return;
  }
  if (b < 32 || b == IAC) return;  // never buffer control bytes or 255
  if (s.line.length() >= kMaxLine) return;

  s.line += static_cast<char>(b);
  if (s.phase != Phase::Password) s.out += static_cast<char>(b);
}

// IAC filter: drops WILL/WONT/DO/DONT + option, SB ... IAC SE; IAC IAC -> literal 255.
void handleRawByte(uint8_t b) {
  switch (s.tn) {
    case Tn::Data:
      if (b == IAC) s.tn = Tn::Iac;
      else handleDataByte(b);
      break;
    case Tn::Iac:
      if (b == IAC) { s.tn = Tn::Data; handleDataByte(b); }
      else if (b >= WILL && b <= DONT) s.tn = Tn::Opt;
      else if (b == SB) s.tn = Tn::Sb;
      else s.tn = Tn::Data;  // NOP, GA, AYT, ... : ignore
      break;
    case Tn::Opt:
      s.tn = Tn::Data;
      break;
    case Tn::Sb:
      if (b == IAC) s.tn = Tn::SbIac;
      break;
    case Tn::SbIac:
      s.tn = (b == SE) ? Tn::Data : Tn::Sb;
      break;
  }
}

// Feed one raw socket byte to the IAC filter, tracking whether real input arrived.
void feedRaw(uint8_t b) {
  bool wasData = s.tn == Tn::Data && b != IAC;
  handleRawByte(b);
  if (wasData) s.gotInput = true;
}

// ---- HAProxy PROXY protocol v1 ("PROXY TCP4 <src> <dst> <sport> <dport>\r\n") ----

const char kProxyTag[] = "PROXY ";
constexpr size_t kProxyTagLen = sizeof(kProxyTag) - 1;

// Could the bytes so far still be the start of a "PROXY " line?
bool proxyPrefixOk() {
  size_t n = s.proxyLen < kProxyTagLen ? s.proxyLen : kProxyTagLen;
  return memcmp(s.proxyBuf, kProxyTag, n) == 0;
}

bool looksLikeIp(const String& v) {
  if (v.length() < 2 || v.length() > 45) return false;
  for (unsigned i = 0; i < v.length(); i++) {
    char c = v[i];
    if (!isxdigit(static_cast<unsigned char>(c)) && c != '.' && c != ':') return false;
  }
  return true;
}

// proxyBuf holds a complete line ending in \r\n: take the source IP if it is TCP4/TCP6.
void applyProxyLine() {
  String line;
  for (size_t i = 0; i + 2 < s.proxyLen; i++) line += static_cast<char>(s.proxyBuf[i]);
  if (!line.startsWith("PROXY TCP4 ") && !line.startsWith("PROXY TCP6 ")) {
    logEvent("[telnet] PROXY header without TCP4/TCP6, keeping " + s.ip);
    return;
  }
  const int start = 11;  // strlen("PROXY TCP4 ")
  int end = line.indexOf(' ', start);
  String src = end > start ? line.substring(start, end) : String();
  if (looksLikeIp(src)) {
    logEvent("[telnet] PROXY " + s.ip + " -> " + src);
    s.ip = src;
  } else {
    logEvent("[telnet] malformed PROXY source, keeping " + s.ip);
  }
}

// No PROXY header: a local client. Start normally and replay anything it already sent.
void startLocal() {
  uint8_t pending[kMaxProxyLine];
  size_t n = s.proxyLen;
  memcpy(pending, s.proxyBuf, n);
  s.proxyLen = 0;
  beginInteractive();
  for (size_t i = 0; i < n && !s.ending; i++) feedRaw(pending[i]);
}

// Wait up to kProxyWaitMs for a PROXY line. The header never reaches the IAC filter,
// the line buffer or gotInput; anything else is replayed as ordinary input.
void pollProxyHeader(size_t& budget) {
  while (budget > 0 && s.client.available()) {
    int c = s.client.read();
    if (c < 0) break;
    budget--;
    s.proxyBuf[s.proxyLen++] = static_cast<uint8_t>(c);
    if (!proxyPrefixOk()) {
      startLocal();
      return;
    }
    if (s.proxyLen >= 2 && s.proxyBuf[s.proxyLen - 2] == '\r' && s.proxyBuf[s.proxyLen - 1] == '\n') {
      applyProxyLine();
      s.proxyLen = 0;
      beginInteractive();
      return;
    }
    if (s.proxyLen >= kMaxProxyLine) {  // no \r\n within the v1 limit: drop it
      logEvent("[telnet] oversized PROXY header, keeping " + s.ip);
      s.proxyLen = 0;
      beginInteractive();
      return;
    }
  }
  if (millis() - s.startMs >= kProxyWaitMs) {
    if (s.proxyLen >= kProxyTagLen) {  // a truncated "PROXY ..." line: discard, don't replay
      logEvent("[telnet] incomplete PROXY header, keeping " + s.ip);
      s.proxyLen = 0;
    }
    startLocal();
  }
}

WiFiClient acceptClient() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  return server.accept();
#else
  return server.available();
#endif
}

}  // namespace

void telnetSetup() {
  server.begin();
  server.setNoDelay(true);
}

void telnetLoop() {
  for (WiFiClient c = acceptClient(); c; c = acceptClient()) {
    if (s.open) {
      // Rate-limited: real-world scans would otherwise flood the serial log.
      droppedSinceLog++;
      if (!dropLogged || millis() - lastDropLogMs >= kDropLogMs) {
        logEvent("[telnet] dropped " + String(droppedSinceLog) + " extra client(s), last from " +
                 c.remoteIP().toString());
        droppedSinceLog = 0;
        lastDropLogMs = millis();
        dropLogged = true;
      }
      c.stop();
    } else {
      startSession(c);
    }
  }
  if (!s.open) return;

  // Bounded read: a client that streams forever must not starve the rest of loop().
  size_t budget = kMaxReadPerLoop;
  if (s.phase == Phase::Proxy) pollProxyHeader(budget);

  uint8_t buf[64];
  while (s.phase != Phase::Proxy && !s.ending && budget > 0 && s.client.available()) {
    int n = s.client.read(buf, budget < sizeof(buf) ? budget : sizeof(buf));
    if (n <= 0) break;
    budget -= n;
    s.lastInputMs = millis();
    for (int i = 0; i < n && !s.ending; i++) feedRaw(buf[i]);
  }
  flush();

  // On disconnect, drain buffered bytes first so the last commands still reach the report.
  if (s.ending || (!s.client.connected() && !s.client.available()) ||
      millis() - s.lastInputMs > kIdleMs) {
    endSession();
  }
}

bool telnetActive() { return s.open; }
