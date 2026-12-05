#!/usr/bin/env bash
# Removes the Sarab autoblock: rules, ipsets, systemd unit and installed files.
# Usage:  sudo ./uninstall-autoblock.sh [--dry-run]
set -euo pipefail

DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
DRY_RUN=0
for a in "$@"; do
  case "$a" in
    --dry-run) DRY_RUN=1 ;;
    *) echo "unknown option: $a (use --dry-run)" >&2; exit 2 ;;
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

UNIT=/etc/systemd/system/sarab-autoblock.service
if (( DRY_RUN )); then
  run systemctl disable --now sarab-autoblock.service
elif [[ -e $UNIT ]]; then
  systemctl disable --now sarab-autoblock.service >/dev/null 2>&1 || true
fi

# Remove rules + sets (uses the repo copy so it works even if /usr/local/sbin is gone).
dry=()
if (( DRY_RUN )); then dry=(--dry-run); fi
bash "$DIR/sarab-autoblock" remove "${dry[@]}"

run rm -f "$UNIT" /usr/local/sbin/sarab-autoblock /etc/sarab/autoblock.conf /etc/sarab/allowlist.txt
run rm -rf /var/lib/sarab-autoblock
if (( DRY_RUN )); then
  echo "+ rmdir /etc/sarab   (if empty)"
else
  rmdir /etc/sarab 2>/dev/null || true
  systemctl daemon-reload
fi
run systemctl reset-failed sarab-autoblock.service 2>/dev/null || true

if (( DRY_RUN )); then
  echo "Dry run finished: nothing was changed."
else
  echo "Sarab autoblock removed. All previously blocked IPs are unblocked."
fi
