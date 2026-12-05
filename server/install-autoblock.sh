#!/usr/bin/env bash
# =============================================================================
# Sarab autoblock ("tripwire") installer for the AWS server.
#
# What it does: any IP that touches TCP port 23 (the honeypot) on the server's
# PUBLIC interface is blocked from every OTHER port for 24 hours (the timer
# restarts on each new hit). Port 23 stays open to it, so the honeypot keeps
# recording the bot. Tailscale (tailscale0), loopback and already-open
# connections are never touched. Blocks survive a reboot.
#
# HOW TO USE (on the server, from the repo folder):
#
#   cd server
#   nano allowlist.txt                       # optional: add your home public IP
#   sudo ./install-autoblock.sh --dry-run    # optional: only prints what it would do
#   sudo ./install-autoblock.sh              # install / update (safe to run again)
#   sudo ./autoblock-status.sh               # blocked IPs + are the rules there?
#   sudo ./uninstall-autoblock.sh            # remove everything
#
# Unblock one IP by hand:  sudo ipset del sarab_block 1.2.3.4
# Wrong interface picked?  sudo AUTOBLOCK_IFACE=ens5 ./install-autoblock.sh
# Force IPv6 off:          sudo AUTOBLOCK_IPV6=no ./install-autoblock.sh
#
# WARNING: running "telnet <server public IP>" from your own network blocks your
# own public IP from SSH for 24 h, unless it is in allowlist.txt. (SSH over
# Tailscale keeps working either way.)
# =============================================================================
set -euo pipefail

DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
DRY_RUN=0
for a in "$@"; do
  case "$a" in
    --dry-run) DRY_RUN=1 ;;
    -h|--help) sed -n '2,27p' "$0"; exit 0 ;;
    *) echo "unknown option: $a (use --dry-run or --help)" >&2; exit 2 ;;
  esac
done

run() {
  if (( DRY_RUN )); then
    printf '+ %s\n' "$*"
  else
    "$@"
  fi
}

if (( ! DRY_RUN )) && [[ $EUID -ne 0 ]]; then
  echo "Please run with sudo:  sudo $0" >&2
  exit 1
fi

# --- 1. public interface ------------------------------------------------------
IFACE=${AUTOBLOCK_IFACE:-}
if [[ -z $IFACE ]] && command -v ip >/dev/null; then
  IFACE=$(ip -4 route show default 2>/dev/null | awk '{for(i=1;i<NF;i++) if($i=="dev"){print $(i+1); exit}}')
  if [[ -z $IFACE ]]; then
    IFACE=$(ip -6 route show default 2>/dev/null | awk '{for(i=1;i<NF;i++) if($i=="dev"){print $(i+1); exit}}')
  fi
fi
if [[ -z $IFACE ]]; then
  if (( DRY_RUN )); then
    IFACE="<public-iface>"
    echo "note: could not detect the default-route interface; using placeholder for the dry run"
  else
    echo "error: could not detect the public interface. Re-run with AUTOBLOCK_IFACE=<name>." >&2
    exit 1
  fi
fi
if [[ $IFACE == tailscale0 || $IFACE == lo ]]; then
  echo "error: default route goes via '$IFACE' (Tailscale exit-node client mode?)." >&2
  echo "       Re-run with AUTOBLOCK_IFACE=<public interface, e.g. ens5>." >&2
  exit 1
fi
echo "Public interface: $IFACE"

# --- 2. IPv6? -----------------------------------------------------------------
IPV6=${AUTOBLOCK_IPV6:-}
if [[ -z $IPV6 ]]; then
  IPV6=no
  if command -v ip >/dev/null && [[ -n $(ip -6 addr show dev "$IFACE" scope global 2>/dev/null) ]]; then
    if command -v ip6tables >/dev/null; then
      IPV6=yes
    else
      echo "note: $IFACE has a public IPv6 but ip6tables is missing; IPv6 is NOT protected."
    fi
  fi
fi
if [[ $IPV6 == yes ]]; then
  echo "IPv6: public address found, protecting IPv6 too"
else
  echo "IPv6: no public IPv6 on $IFACE (or disabled), IPv4 only"
fi

# --- 3. packages --------------------------------------------------------------
if ! command -v ipset >/dev/null || ! command -v iptables >/dev/null; then
  run apt-get update -qq
  run env DEBIAN_FRONTEND=noninteractive apt-get install -y -qq ipset iptables
fi

# --- 4. files -----------------------------------------------------------------
run install -d -m 755 /etc/sarab /var/lib/sarab-autoblock
run install -m 755 "$DIR/sarab-autoblock" /usr/local/sbin/sarab-autoblock
run install -m 644 "$DIR/allowlist.txt" /etc/sarab/allowlist.txt
if (( DRY_RUN )); then
  printf '+ write /etc/sarab/autoblock.conf: IFACE=%s IPV6=%s ALLOWLIST=/etc/sarab/allowlist.txt\n' "$IFACE" "$IPV6"
else
  cat > /etc/sarab/autoblock.conf <<EOF
# written by install-autoblock.sh; re-run the installer to change
IFACE=$IFACE
IPV6=$IPV6
ALLOWLIST=/etc/sarab/allowlist.txt
EOF
fi
run install -m 644 "$DIR/sarab-autoblock.service" /etc/systemd/system/sarab-autoblock.service

# --- 5. apply now + enable on boot ---------------------------------------------
if (( DRY_RUN )); then
  echo "--- rules that 'sarab-autoblock apply' would create: ---"
  AUTOBLOCK_IFACE=$IFACE AUTOBLOCK_IPV6=$IPV6 AUTOBLOCK_ALLOWLIST="$DIR/allowlist.txt" \
    bash "$DIR/sarab-autoblock" apply --dry-run
  echo "--- end ---"
  run systemctl daemon-reload
  run systemctl enable sarab-autoblock.service
  run systemctl restart sarab-autoblock.service
else
  systemctl daemon-reload
  systemctl enable sarab-autoblock.service >/dev/null 2>&1
  # restart = save current blocks (ExecStop) then re-apply (ExecStart)
  systemctl restart sarab-autoblock.service
fi

if (( DRY_RUN )); then DONE="Dry run finished: nothing was changed."; else DONE="Installed."; fi
cat <<EOF

$DONE
Check it:  sudo $DIR/autoblock-status.sh

!!! WARNING !!!
Testing with "telnet <this server's public IP>" from your own network will
block YOUR public IP from SSH and every other port for 24 hours, unless that IP
is in $DIR/allowlist.txt (then re-run this installer). Your current SSH session
stays up. SSH over Tailscale (100.x address) is never blocked.
EOF
ME=${SSH_CLIENT:-}
ME=${ME%% *}
if [[ -z $ME ]] && command -v who >/dev/null; then
  ME=$(who -m 2>/dev/null | sed -n 's/.*(\(.*\)).*/\1/p')
fi
if [[ -n $ME ]]; then
  echo "Your current SSH client IP is: $ME  (add it to allowlist.txt if it is your public IP)"
fi
