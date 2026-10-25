#!/bin/zsh
# Persistent driver-state heartbeat.
# The unified log and /var/log/system.log do not survive a hard freeze/reset;
# this appends a status block to disk and syncs it every 5 seconds, so the
# last block before a freeze is the last known driver state.
set -u
cd "$(dirname "$0")/.." || exit 1
LOG=heartbeat.log
while true; do
  {
    date "+%Y-%m-%d %H:%M:%S"
    ./tools/rtl8192ee-status 2>&1
    echo "---"
  } >> "$LOG"
  sync
  sleep 5
done
