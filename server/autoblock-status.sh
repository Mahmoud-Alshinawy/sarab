#!/usr/bin/env bash
# Shows the Sarab autoblock state: blocked IP count, the 20 most recent blocks
# with time remaining, and whether the rules are in place.
# Usage:  sudo ./autoblock-status.sh
set -uo pipefail

if [[ $EUID -ne 0 ]]; then
  echo "Please run with sudo:  sudo $0" >&2
  exit 1
fi

CHAIN=SARAB_AUTOBLOCK
ok()  { printf '  [OK]      %s\n' "$1"; }
bad() { printf '  [MISSING] %s\n' "$1"; }

show_set() {
  local set=$1 label=$2 count
  if ! ipset list -n "$set" >/dev/null 2>&1; then
    echo "$label: set '$set' does not exist"
    return
  fi
  count=$(ipset list "$set" | awk '/^Number of entries:/{print $4}')
  echo "$label blocked IPs: ${count:-0}"
  if [[ ${count:-0} -gt 0 ]]; then
    echo "  Most recent (newest first, max 20):"
    # Every block starts at 7 days, so most time left = most recent hit.
    ipset list "$set" | awk '/^Members:/{m=1; next} m && NF>=3 && $2=="timeout"{print $3, $1}' \
      | sort -rn | head -n 20 \
      | awk '{printf "    %-40s %dd %02dh %02dm left\n", $2, int($1/86400), int(($1%86400)/3600), int(($1%3600)/60)}'
  fi
}

check_rules() {
  local ipt=$1 block=$2 label=$3 jump
  if ! command -v "$ipt" >/dev/null; then return; fi
  echo "$label rules:"
  jump=$($ipt -w -S INPUT 2>/dev/null | grep -- "-j $CHAIN\$" || true)
  if [[ -n $jump ]]; then ok "INPUT jump: $jump"; else bad "INPUT jump to $CHAIN"; fi
  local rules
  rules=$($ipt -w -S "$CHAIN" 2>/dev/null || true)
  if grep -q -- "--ctstate RELATED,ESTABLISHED -j ACCEPT" <<<"$rules"; then ok "established connections accepted first"; else bad "ESTABLISHED,RELATED accept"; fi
  if grep -q -- "-j RETURN" <<<"$rules" && grep -q -- "--match-set sarab_allow" <<<"$rules"; then ok "allowlist RETURN"; else bad "allowlist RETURN"; fi
  if grep -q -- "--dport 23 -j SET --add-set $block src" <<<"$rules"; then ok "(a) tcp/23 adds source to $block"; else bad "(a) tcp/23 -> add to $block"; fi
  if grep -q -- "--match-set $block src -j DROP" <<<"$rules"; then ok "(b) $block dropped on all other ports"; else bad "(b) drop $block"; fi
}

echo "== Sarab autoblock =="
if [[ -r /etc/sarab/autoblock.conf ]]; then
  grep -E '^(IFACE|IPV6)=' /etc/sarab/autoblock.conf | sed 's/^/config: /'
fi
printf 'service: %s (enabled: %s)\n' \
  "$(systemctl is-active sarab-autoblock.service 2>/dev/null)" \
  "$(systemctl is-enabled sarab-autoblock.service 2>/dev/null)"
echo
show_set sarab_block IPv4
check_rules iptables sarab_block IPv4
if ipset list -n sarab_block6 >/dev/null 2>&1; then
  echo
  show_set sarab_block6 IPv6
  check_rules ip6tables sarab_block6 IPv6
fi
