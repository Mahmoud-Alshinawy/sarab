// Sarab fake BusyBox shell. Pure C++17, no Arduino headers.
// No <regex>, <sstream>, <iostream> or exceptions (ESP32 flash budget).
// Every line break in output is "\r\n" (Telnet).
#include "responder.h"

#include <cctype>
#include <cstddef>
#include <cstring>

namespace {

const size_t kMaxFiles = 32;
const size_t kMaxOutput = 2048;

typedef std::vector<std::string> Args;

// ---------------------------------------------------------------- fixed text

const char* kUnameA =
    "Linux ipcam 3.10.14 #1 PREEMPT Tue Mar 12 10:40:02 CST 2019 armv7l GNU/Linux";

const char* kCpuinfo =
    "Processor\t: ARMv7 Processor rev 5 (v7l)\r\n"
    "processor\t: 0\r\n"
    "BogoMIPS\t: 400.00\r\n"
    "Features\t: swp half thumb fastmult vfp edsp neon vfpv3 tls vfpv4 idiva idivt\r\n"
    "CPU implementer\t: 0x41\r\n"
    "CPU architecture: 7\r\n"
    "CPU variant\t: 0x0\r\n"
    "CPU part\t: 0xc07\r\n"
    "CPU revision\t: 5\r\n"
    "\r\n"
    "Hardware\t: Generic Hi3518EV200 (Flattened Device Tree)\r\n"
    "Revision\t: 0000\r\n"
    "Serial\t\t: 0000000000000000";

const char* kPasswd =
    "root:x:0:0:root:/root:/bin/sh\r\n"
    "daemon:x:1:1:daemon:/usr/sbin:/bin/false\r\n"
    "bin:x:2:2:bin:/bin:/bin/false\r\n"
    "sys:x:3:3:sys:/dev:/bin/false\r\n"
    "nobody:x:65534:65534:nobody:/home:/bin/false";

const char* kMounts =
    "rootfs / rootfs rw 0 0\r\n"
    "/dev/root / squashfs ro,relatime 0 0\r\n"
    "proc /proc proc rw,relatime 0 0\r\n"
    "sysfs /sys sysfs rw,relatime 0 0\r\n"
    "tmpfs /dev tmpfs rw,relatime,size=29264k 0 0\r\n"
    "tmpfs /tmp tmpfs rw,relatime 0 0\r\n"
    "devpts /dev/pts devpts rw,relatime,mode=600 0 0\r\n"
    "/dev/mtdblock4 /mnt/mtd jffs2 rw,relatime 0 0";

const char* kFree =
    "             total       used       free     shared    buffers     cached\r\n"
    "Mem:         60528      41236      19292          0       2148      18560\r\n"
    "-/+ buffers/cache:      20528      40000\r\n"
    "Swap:            0          0          0";

const char* kPs =
    "  PID USER       VSZ STAT COMMAND\r\n"
    "    1 root      1616 S    init\r\n"
    "    2 root         0 SW   [kthreadd]\r\n"
    "    3 root         0 SW   [ksoftirqd/0]\r\n"
    "  387 root      1612 S    /sbin/syslogd\r\n"
    "  412 root     21240 S    /usr/bin/ipcam_app\r\n"
    "  503 root      1620 S    telnetd\r\n"
    "  540 root      1624 S    -sh\r\n"
    "  561 root      1620 R    ps";

const char* kHelp =
    "Built-in commands:\r\n"
    "------------------\r\n"
    "\t. : [ [[ alias bg break cd chdir command continue echo eval exec\r\n"
    "\texit export false fg getopts hash help history jobs kill let\r\n"
    "\tlocal printf pwd read readonly return set shift source test times\r\n"
    "\ttrap true type ulimit umask unalias unset wait";

const char* kBusyboxBanner =
    "BusyBox v1.19.4 (2019-03-12 10:38:51 CST) multi-call binary.";

const char* kCurlHead =
    "  % Total    % Received % Xferd  Average Speed   Time    Time     Time  Current\r\n"
    "                                 Dload  Upload   Total   Spent    Left  Speed\r\n"
    "100 45212  100 45212    0     0   312k      0 --:--:-- --:--:-- --:--:--  312k";

const char* kRootDirs[] = {"bin", "dev", "etc", "home", "lib", "mnt", "proc",
                           "root", "sbin", "sys", "tmp", "usr", "var"};

const char* kKnownDirs[] = {"/",        "/bin",     "/dev",     "/etc",    "/home",
                            "/lib",     "/mnt",     "/proc",    "/root",   "/sbin",
                            "/sys",     "/tmp",     "/usr",     "/var",    "/usr/bin",
                            "/usr/sbin", "/var/run", "/var/tmp", "/dev/shm", "/mnt/mtd",
                            "/etc/init.d"};

const char* kBusyboxApplets[] = {"cat",  "cd",    "chmod", "crontab", "echo", "free",
                                 "id",   "ls",    "nproc", "ps",      "pwd",  "rm",
                                 "sh",   "tftp",  "uname", "wget",    "whoami"};

// ---------------------------------------------------------------- helpers

template <size_t N>
bool inList(const char* const (&list)[N], const std::string& s) {
    for (size_t i = 0; i < N; ++i)
        if (s == list[i]) return true;
    return false;
}

std::string toLower(const std::string& s) {
    std::string r(s);
    for (size_t i = 0; i < r.size(); ++i)
        r[i] = (char)std::tolower((unsigned char)r[i]);
    return r;
}

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace((unsigned char)s[b])) ++b;
    while (e > b && std::isspace((unsigned char)s[e - 1])) --e;
    return s.substr(b, e - b);
}

void appendLine(std::string& out, const std::string& text) {
    if (text.empty()) return;
    if (!out.empty()) out += "\r\n";
    out += text;
}

// Split on ; && || (left to right, no quote awareness).
Args splitChain(const std::string& line) {
    Args parts;
    std::string cur;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        bool two = i + 1 < line.size() && line[i + 1] == c && (c == '&' || c == '|');
        if (c == ';' || two) {
            parts.push_back(cur);
            cur.clear();
            if (two) ++i;
        } else {
            cur += c;
        }
    }
    parts.push_back(cur);
    return parts;
}

// Whitespace tokenizer; strips single/double quotes.
Args tokenize(const std::string& s) {
    Args out;
    std::string cur;
    bool have = false;
    char quote = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (quote) {
            if (c == quote) quote = 0;
            else cur += c;
        } else if (c == '"' || c == '\'') {
            quote = c;
            have = true;
        } else if (std::isspace((unsigned char)c)) {
            if (have) out.push_back(cur);
            cur.clear();
            have = false;
        } else {
            cur += c;
            have = true;
        }
    }
    if (have) out.push_back(cur);
    return out;
}

std::string normalizePath(const std::string& path) {
    Args stack;
    std::string seg;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/') {
            if (seg == "..") {
                if (!stack.empty()) stack.pop_back();
            } else if (!seg.empty() && seg != ".") {
                stack.push_back(seg);
            }
            seg.clear();
        } else {
            seg += path[i];
        }
    }
    std::string r;
    for (size_t i = 0; i < stack.size(); ++i) r += "/" + stack[i];
    return r.empty() ? "/" : r;
}

std::string resolve(const FakeShell& sh, const std::string& p) {
    if (!p.empty() && p[0] == '/') return normalizePath(p);
    return normalizePath(sh.cwd + "/" + p);
}

std::string baseName(const std::string& p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

std::string parentOf(const std::string& p) {
    size_t s = p.find_last_of('/');
    if (s == std::string::npos || s == 0) return "/";
    return p.substr(0, s);
}

bool hasFile(const FakeShell& sh, const std::string& full) {
    for (size_t i = 0; i < sh.files.size(); ++i)
        if (sh.files[i] == full) return true;
    return false;
}

void addFile(FakeShell& sh, const std::string& full) {
    if (full.empty() || full == "/" || hasFile(sh, full)) return;
    if (sh.files.size() >= kMaxFiles) return;  // cap: ignore new entries
    sh.files.push_back(full);
}

void removeFile(FakeShell& sh, const std::string& full) {
    for (size_t i = 0; i < sh.files.size(); ++i) {
        if (sh.files[i] == full) {
            sh.files.erase(sh.files.begin() + (long)i);
            return;
        }
    }
}

bool isDir(const std::string& p) { return inList(kKnownDirs, p); }

// "http://1.2.3.4:8080/bins/x.arm7?a=b" -> host "1.2.3.4", file "x.arm7"
void parseUrl(const std::string& url, std::string& host, std::string& file) {
    std::string rest = url;
    size_t scheme = rest.find("://");
    if (scheme != std::string::npos) rest = rest.substr(scheme + 3);
    size_t slash = rest.find('/');
    host = slash == std::string::npos ? rest : rest.substr(0, slash);
    size_t colon = host.find(':');
    if (colon != std::string::npos) host = host.substr(0, colon);
    std::string path = slash == std::string::npos ? "" : rest.substr(slash);
    size_t q = path.find_first_of("?#");
    if (q != std::string::npos) path = path.substr(0, q);
    file = baseName(path);
    if (file.empty()) file = "index.html";
}

std::string progressLine(const std::string& name) {
    std::string n = name;
    if (n.size() < 20) n.append(20 - n.size(), ' ');
    return n + " 100% |*******************************| 45212   0:00:00 ETA";
}

// ---------------------------------------------------------------- commands

std::string dispatch(FakeShell& sh, Args argv, int depth);

std::string cmdLs(FakeShell& sh, const Args& a) {
    std::string target;
    for (size_t i = 1; i < a.size(); ++i)
        if (a[i].empty() || a[i][0] != '-') { target = a[i]; break; }
    std::string dir = target.empty() ? sh.cwd : resolve(sh, target);
    if (!isDir(dir)) {
        if (hasFile(sh, dir)) return target;
        return "ls: " + target + ": No such file or directory";
    }
    Args names;
    if (dir == "/") {
        for (size_t i = 0; i < sizeof(kRootDirs) / sizeof(kRootDirs[0]); ++i)
            names.push_back(kRootDirs[i]);
    } else if (dir == "/etc") {
        names.push_back("group");
        names.push_back("hosts");
        names.push_back("init.d");
        names.push_back("inittab");
        names.push_back("passwd");
        names.push_back("resolv.conf");
    } else if (dir == "/bin") {
        names.push_back("busybox");
        names.push_back("sh");
    }
    for (size_t i = 0; i < sh.files.size(); ++i)
        if (parentOf(sh.files[i]) == dir) names.push_back(baseName(sh.files[i]));
    std::string out;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i) out += "  ";
        out += names[i];
    }
    return out;
}

std::string cmdCd(FakeShell& sh, const Args& a) {
    std::string arg = a.size() > 1 ? a[1] : "~";
    std::string dir = (arg == "~") ? "/root" : resolve(sh, arg);
    if (!isDir(dir)) return "-sh: cd: can't cd to " + arg + ": No such file or directory";
    sh.cwd = dir;
    return "";
}

std::string cmdCat(FakeShell& sh, const Args& a) {
    std::string out;
    for (size_t i = 1; i < a.size(); ++i) {
        if (!a[i].empty() && a[i][0] == '-') continue;
        std::string p = resolve(sh, a[i]);
        if (p == "/proc/cpuinfo") appendLine(out, kCpuinfo);
        else if (p == "/etc/passwd") appendLine(out, kPasswd);
        else if (p == "/proc/mounts") appendLine(out, kMounts);
        else if (hasFile(sh, p)) continue;  // fake file: no content
        else if (isDir(p)) appendLine(out, "cat: read error: Is a directory");
        else appendLine(out, "cat: " + a[i] + ": No such file or directory");
    }
    return out;
}

std::string cmdUname(const Args& a) {
    if (a.size() < 2) return "Linux";
    const std::string& f = a[1];
    if (f == "-a") return kUnameA;
    if (f == "-m") return "armv7l";
    if (f == "-r") return "3.10.14";
    if (f == "-n") return "ipcam";
    return "Linux";
}

std::string cmdEcho(const Args& a) {
    std::string out;
    bool first = true;
    for (size_t i = 1; i < a.size(); ++i) {
        if (first && (a[i] == "-e" || a[i] == "-n" || a[i] == "-ne" || a[i] == "-en")) continue;
        if (!first) out += " ";
        out += a[i];
        first = false;
    }
    return out;
}

std::string cmdWget(FakeShell& sh, const Args& a) {
    std::string url, outName;
    for (size_t i = 1; i < a.size(); ++i) {
        if (a[i] == "-O" && i + 1 < a.size()) outName = a[++i];
        else if (a[i].compare(0, 2, "-O") == 0 && a[i].size() > 2) outName = a[i].substr(2);
        else if (!a[i].empty() && a[i][0] != '-') url = a[i];
    }
    if (url.empty()) return "wget: missing URL";
    std::string host, file;
    parseUrl(url, host, file);
    std::string name = outName.empty() ? file : outName;
    if (name != "-") addFile(sh, resolve(sh, name));
    return "Connecting to " + host + " (" + host + ":80)\r\n" + progressLine(baseName(name));
}

std::string cmdCurl(FakeShell& sh, const Args& a) {
    std::string url, outName;
    for (size_t i = 1; i < a.size(); ++i) {
        if (a[i] == "-o" && i + 1 < a.size()) outName = a[++i];
        else if (!a[i].empty() && a[i][0] != '-') url = a[i];
    }
    if (url.empty()) return "curl: try 'curl --help' for more information";
    std::string host, file;
    parseUrl(url, host, file);
    std::string name = outName.empty() ? file : outName;
    if (name != "-") addFile(sh, resolve(sh, name));
    return kCurlHead;
}

// busybox tftp -g -r remote [-l local] host
std::string cmdTftp(FakeShell& sh, const Args& a) {
    std::string remote, local;
    for (size_t i = 1; i < a.size(); ++i) {
        if (a[i] == "-r" && i + 1 < a.size()) remote = a[++i];
        else if (a[i] == "-l" && i + 1 < a.size()) local = a[++i];
    }
    std::string name = local.empty() ? remote : local;
    if (name.empty()) return "tftp: missing file name";
    addFile(sh, resolve(sh, name));
    return progressLine(baseName(name));
}

std::string cmdRm(FakeShell& sh, const Args& a) {
    for (size_t i = 1; i < a.size(); ++i)
        if (!a[i].empty() && a[i][0] != '-') removeFile(sh, resolve(sh, a[i]));
    return "";
}

std::string cmdBusybox(FakeShell& sh, const Args& a, int depth) {
    if (a.size() < 2) return kBusyboxBanner;
    if (!inList(kBusyboxApplets, a[1])) return a[1] + ": applet not found";
    Args rest(a.begin() + 1, a.end());
    return dispatch(sh, rest, depth + 1);
}

std::string dispatch(FakeShell& sh, Args argv, int depth) {
    if (argv.empty() || depth > 4) return "";
    std::string cmd = argv[0];

    if (cmd.compare(0, 2, "./") == 0) return "";
    if (cmd == "busybox" || cmd == "/bin/busybox") return cmdBusybox(sh, argv, depth);

    // /bin/ls, /usr/bin/wget, ... -> applet name
    std::string name = cmd;
    if (cmd[0] == '/') {
        name = baseName(cmd);
        if (!inList(kBusyboxApplets, name)) return "-sh: " + cmd + ": not found";
    }

    if (name == "enable" || name == "system" || name == "shell" || name == "sh") return "";
    if (name == "whoami") return "root";
    if (name == "id") return "uid=0(root) gid=0(root)";
    if (name == "uname") return cmdUname(argv);
    if (name == "pwd") return sh.cwd;
    if (name == "cd") return cmdCd(sh, argv);
    if (name == "ls") return cmdLs(sh, argv);
    if (name == "cat") return cmdCat(sh, argv);
    if (name == "nproc") return "1";
    if (name == "free") return kFree;
    if (name == "ps") return kPs;
    if (name == "help") return kHelp;
    if (name == "echo") return cmdEcho(argv);
    if (name == "wget") return cmdWget(sh, argv);
    if (name == "curl") return cmdCurl(sh, argv);
    if (name == "tftp") return cmdTftp(sh, argv);
    if (name == "rm") return cmdRm(sh, argv);
    if (name == "chmod" || name == "crontab") return "";
    return "-sh: " + cmd + ": not found";
}

// One chain element: strip pipe, handle redirects, dispatch.
std::string respondOne(FakeShell& sh, const std::string& part) {
    std::string cmd = part;
    size_t pipe = cmd.find('|');
    if (pipe != std::string::npos) cmd = cmd.substr(0, pipe);
    Args toks = tokenize(trim(cmd));

    bool silent = false;
    std::string redirectTo;
    Args argv;
    for (size_t i = 0; i < toks.size(); ++i) {
        const std::string& t = toks[i];
        if (t == "2>&1" || t == "&>/dev/null") { silent = true; continue; }
        size_t skip = 0;
        if (t.compare(0, 3, "1>>") == 0 || t.compare(0, 3, "2>>") == 0) skip = 3;
        else if (t.compare(0, 2, ">>") == 0 || t.compare(0, 2, "1>") == 0 ||
                 t.compare(0, 2, "2>") == 0) skip = 2;
        else if (t[0] == '>') skip = 1;
        if (!skip) { argv.push_back(t); continue; }
        std::string target = t.substr(skip);
        if (target.empty() && i + 1 < toks.size()) target = toks[++i];
        if (target == "/dev/null" || t[0] == '2') silent = true;
        else if (!target.empty()) redirectTo = target;
    }
    std::string out = dispatch(sh, argv, 0);
    if (!redirectTo.empty()) {
        addFile(sh, resolve(sh, redirectTo));
        return "";
    }
    return silent ? "" : out;  // spec: >/dev/null and 2>&1 both silence
}

}  // namespace

std::string respondChain(FakeShell& sh, const std::string& line) {
    Args parts = splitChain(line);
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (trim(parts[i]).empty()) continue;
        appendLine(out, respondOne(sh, parts[i]));
        if (out.size() >= kMaxOutput) break;
    }
    if (out.size() > kMaxOutput) out.resize(kMaxOutput);
    return out;
}

bool isHighRisk(const std::string& cmd) {
    static const char* kPatterns[] = {
        "wget",    "curl",      "tftp",   "ftpget",          "chmod +x", "chmod 777",
        "/tmp/",   "xmrig",     "miner",  "authorized_keys", "crontab",  "rm -rf",
        "nc -e",   "base64 -d", "/dev/tcp", ".sh"};
    std::string l = toLower(cmd);
    for (size_t i = 0; i < sizeof(kPatterns) / sizeof(kPatterns[0]); ++i)
        if (l.find(kPatterns[i]) != std::string::npos) return true;
    return false;
}

bool isWeakPassword(const std::string& pass) {
    static const char* kWeak[] = {"admin",   "root",  "123456",  "12345", "password", "xc3511",
                                  "vizxv",   "888888", "default", "54321", "1234"};
    return inList(kWeak, pass);
}
