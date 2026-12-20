#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Cleanly removes MINI-EntryNav2-MINIStats (worker systemd unit, binary, and MiniStatsApp).
set -eu

say() { echo "uninstall: $*"; }

systemctl stop mini-stats-worker.service 2>/dev/null || true
rm -f /run/systemd/system/mini-stats-worker.service /tmp/mini_stats_worker /tmp/mini_stats.sock /tmp/mini_stats_last.txt
rm -rf /var/local/mini-stats

mount -o remount,rw /
trap 'sync; mount -o remount,ro / || true' EXIT
rm -f /etc/systemd/system/multi-user.target.wants/mini-stats-worker.service
rm -f /etc/systemd/system/mini-stats-worker.service
rm -rf /opt/mini-stats
rm -rf /opt/hmi/data/ro/Plugins/MiniStatsApp
sync
mount -o remount,ro /
trap - EXIT
grep ' / ' /proc/mounts | grep -q ' ro[, ]' || say "WARN: verify root mount is ro before power-off!"

if [ "${1:-}" = "--purge" ]; then
    rm -rf /var/local/data/MiniStatsApp
    say "purged /var/local/data/MiniStatsApp"
fi

systemctl daemon-reload
say "uninstall complete. Reboot head unit to finish."
