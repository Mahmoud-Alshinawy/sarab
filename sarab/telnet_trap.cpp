// Telnet trap: fake IP-camera login + BusyBox shell on port 23.
// Nothing typed here is ever executed; respondChain() is the only source of shell output.
#include <Arduino.h>
#include <WiFi.h>
#include <string>

#include "telnet_trap.h"
#include "responder.h"

namespace {

constexpr uint16_t kPort = 23;
constexpr uint32_t kIdleMs = 120000;
constexpr uint16_t kMaxCommands = 80;
constexpr size_t kMaxLine = 300;
constexpr size_t kMaxReadPerLoop = 512;
constexpr size_t kMaxReport = 3000;
constexpr uint32_t kConnectCooldownMs = 300000;
constexpr uint32_t kRepeatAlertMs = 300000;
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

enum class Phase { Login, Password, Shell };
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
  FakeShell shell;
  String out;  // pending output, flushed once per loop
};

WiFiServer server(kPort);
Session s;

// Repeat-alert suppression for 🟠/🔴 (🟡 uses cooldownOK).
String lastAlertIp;
uint32_t lastLoginAlertMs = 0;
uint32_t lastRiskAlertMs = 0;
bool loginAlertSent = false;
bool riskAlertSent = false;

bool recentlyAlerted(bool sent, uint32_t lastMs) {
  return sent && s.ip == lastAlertIp && millis() - lastMs < kRepeatAlertMs;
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
  logEvent("[telnet] " + s.ip + " session closed (" + String(s.commandCount) + " cmds)");
  if (s.gotInput) queueReport(buildReport());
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
  s.shell = FakeShell();
  s.out = "";

  logEvent("[telnet] connect from " + s.ip);
  if (cooldownOK("tn:" + s.ip, kConnectCooldownMs)) {  // own key: don't share the web trap's slot
    queueAlert("🟡 اتصال Telnet بالكاميرا الوهمية من " + s.ip);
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
    if (!recentlyAlerted(loginAlertSent, lastLoginAlertMs)) {
      queueAlert("🟠 محاولة دخول Telnet من " + s.ip + "\nالمستخدم: " + clip(s.user, kMaxCredField) +
                 "\nكلمة المرور: " + clip(pass, kMaxCredField));
      lastAlertIp = s.ip;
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

  std::string cmdStd = toStd(cmd);
  if (isHighRisk(cmdStd)) {
    bumpSeverity(Severity::High);
    if (!s.riskAlerted) {
      s.riskAlerted = true;
      if (!recentlyAlerted(riskAlertSent, lastRiskAlertMs)) {
        queueAlert("🔴 أمر خطير عبر Telnet من " + s.ip + "\nالأمر: " + clip(cmd, kMaxAlertCmd));
        lastAlertIp = s.ip;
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
      logEvent("[telnet] extra client " + c.remoteIP().toString() + " dropped");
      c.stop();
    } else {
      startSession(c);
    }
  }
  if (!s.open) return;

  // Bounded read: a client that streams forever must not starve the rest of loop().
  uint8_t buf[64];
  size_t budget = kMaxReadPerLoop;
  while (!s.ending && budget > 0 && s.client.available()) {
    int n = s.client.read(buf, budget < sizeof(buf) ? budget : sizeof(buf));
    if (n <= 0) break;
    budget -= n;
    s.lastInputMs = millis();
    for (int i = 0; i < n && !s.ending; i++) {
      bool wasData = s.tn == Tn::Data && buf[i] != IAC;
      handleRawByte(buf[i]);
      if (wasData) s.gotInput = true;
    }
  }
  flush();

  // On disconnect, drain buffered bytes first so the last commands still reach the report.
  if (s.ending || (!s.client.connected() && !s.client.available()) ||
      millis() - s.lastInputMs > kIdleMs) {
    endSession();
  }
}

bool telnetActive() { return s.open; }
