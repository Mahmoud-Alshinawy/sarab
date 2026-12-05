<div align="center">

<img src="docs/img/hook.jpg" alt="Sarab" width="720">

# Sarab · سراب

**A 40-riyal honeypot that tells small businesses, in Arabic, when a hacker is inside their network.**

جهاز صغير يتنكّر ككاميرا مراقبة. أي أحد يلمسه… يعني دخيل.

Built for **TrustHack 2026**

</div>

---

## The problem

Clinics, shops and small offices have no security team. When a device on their network gets infected, nobody notices for weeks.
Big companies catch intruders with *honeypots*: fake devices that only an attacker would ever touch. Honeypots cost thousands and need experts to run.

## What Sarab does

Sarab is an ESP32 board that shows up on the network as a cheap IP camera (`IPCAM-3F2A`). It exposes a camera login page on port 80 and a Telnet login on port 23, which is exactly what botnets like Mirai hunt for.

No legitimate person or device has any reason to touch it, so **every touch is an intruder, with no false alarms**.
The owner gets instant Telegram alerts and a plain-Arabic AI report that says what happened and which device to unplug.

**Nothing the attacker types is ever executed.** Every response comes from a scripted fake BusyBox shell, so the attacker believes it worked.

| Alert | When |
|---|---|
| 🟡 | Someone connects to the fake camera (web or Telnet) |
| 🟠 | A login attempt, with the username and password used |
| 🔴 | A dangerous command (download, `chmod +x`, running malware, …) |
| 📋 | When the session ends: an Arabic AI report covering what happened, the goal, the severity and what to do |

---

## Screenshots

### 1 · Setup in two minutes
Plug it in and join the `Sarab-Setup` Wi-Fi. The setup page opens by itself. Pick your network, then send one code to the Telegram bot.

<img src="docs/img/setup-page.jpg" alt="Setup page" width="49%"> <img src="docs/img/pairing.jpg" alt="Pairing code" width="49%">

### 2 · An infected PC attacks the "camera"
The attacker logs in and runs a real Mirai download command. The fake shell plays along, and the owner's phone lights up.

<img src="docs/img/attack.jpg" alt="Live attack with Telegram alerts" width="100%">

### 3 · A report in Arabic, written for non-experts
The owner doesn't need to know what Telnet is. Sarab says **which device to find on the router and disconnect**.

<img src="docs/img/report.jpg" alt="Arabic AI report" width="100%">

### 4 · Real bots from the internet
We exposed Sarab to the internet through a relay server, and real botnets found it within minutes. Each card is an unedited Telegram alert.

<img src="docs/img/tg-first-bot.jpg" alt="First real bot" width="49%"> <img src="docs/img/tg-huawei-bot.jpg" alt="Bot trying Huawei default credentials" width="49%">
<img src="docs/img/tg-report.png" alt="Report for an internet bot" width="60%">

For internet bots, the report says *"no action needed: an internet bot hit the trap"*, so it doesn't cry wolf.

### 5 · Every bot is banned from the real server
Any address that touches the trap on the relay is automatically banned from every other port on the server for 7 days.

<img src="docs/img/autoban.jpg" alt="Auto-ban" width="100%">

### The hardware

<img src="docs/img/board.jpg" alt="Sarab board" width="100%">

---

## How it works

```
                    ┌──────────────── Sarab (ESP32) ────────────────┐
 attacker ──► :80   │  web_trap      fake camera login page         │
          ──► :23   │  telnet_trap   fake login + BusyBox shell     │──► Telegram 🟡 🟠 🔴
                    │  responder     scripted replies, never runs   │
                    │  net           alert queue, LLM report        │──► LLM ──► Telegram 📋
                    │  setup         captive portal + pairing       │
                    └───────────────────────────────────────────────┘

 optional, internet exposure:
 internet bots ──► AWS :23 (HAProxy, PROXY protocol) ──► Tailscale ──► Sarab
                       └─► autoblock: the bot's IP is dropped on every other port for 7 days
```

- **Zero false positives by design.** It's a decoy; nobody has a reason to touch it.
- **Safe to expose.** It's a microcontroller returning canned text. There is no Linux to take over and nothing executes.
- **Private by design.** Only the attacker's own actions are logged. The AI receives the attack log inside a prompt that treats it as untrusted data.
- **Cost.** About 40 SAR of hardware, plus about $0.001 of AI per report.

---

## Build and flash

You need an ESP32 dev board (classic ESP32), a USB cable and [arduino-cli](https://arduino.github.io/arduino-cli/).

```bash
arduino-cli core install esp32:esp32 --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
arduino-cli lib install ArduinoJson

cp sarab/config.example.h sarab/config.h      # then fill in the values below
arduino-cli compile sarab                     # board and partition come from sarab/sketch.yaml
arduino-cli upload -p <PORT> sarab
```

`sarab/config.h` (gitignored) holds the vendor settings:

| Setting | What it is |
|---|---|
| `TG_TOKEN`, `TG_BOT_USERNAME` | Your Telegram bot from [@BotFather](https://t.me/BotFather) |
| `LLM_URL`, `LLM_KEY`, `LLM_MODEL` | Any OpenAI-compatible `/chat/completions` endpoint |
| `CAM_HOSTNAME` | The name the fake camera uses on the network |

The owner's Wi-Fi and Telegram chat are **not** in the code. They are entered on the setup page and saved on the device.
To set it up again, hold **BOOT** for 3 seconds.

### Optional: expose it to the internet

`server/` contains the auto-ban for a Linux relay server (tested on Ubuntu on AWS):

```bash
cd server
sudo ./install-autoblock.sh --dry-run   # shows what it would do
sudo ./install-autoblock.sh             # install (safe to run again)
sudo ./autoblock-status.sh              # list banned IPs and check the rules
```

Add your own public IP to `server/allowlist.txt` first, or testing from home bans you from SSH for 7 days.

---

## Repository layout

```
sarab/          ESP32 firmware (Arduino)
  sarab.ino       boot: setup mode or traps
  web_trap.*      fake camera web login (port 80)
  telnet_trap.*   fake Telnet login + session handling (port 23)
  responder.*     fake BusyBox shell: pure C++17, no Arduino headers
  net.*           Wi-Fi, Telegram alert queue, LLM report
  setup.*         first-run captive portal, Telegram pairing, BOOT reset
server/         auto-ban for the internet relay (iptables + ipset + systemd)
tests/          host-side tests for the fake shell
docs/img/       screenshots
```

### Tests

The fake shell is plain C++, so it's tested on a normal computer:

```bash
g++ -std=c++17 -Wall -Isarab tests/responder_test.cpp sarab/responder.cpp -o rt && ./rt
```

---

## Roadmap

- SSH trap (port 22)
- One-tap blocking of the infected device on the router
- Flood guard for very noisy internet bots

<div align="center">

**سراب: السراب اللي يصيد الهاكرز**

</div>
