#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Persistent installer for MINI-EntryNav2-MINIStats (worker + optional MiniStatsApp.tar).
# Remounts / rw ONLY for the systemd unit + PluginApp write, runs sync, and restores / ro.
set -eu

say() { echo "install: $*"; }
die() { echo "install: ERROR: $*" >&2; exit 1; }

case "$0" in
*/*) HERE=${0%/*} ;;
*)   HERE=. ;;
esac
HERE=$(cd "$HERE" && pwd)

BIN_DIR="$HERE"
[ -f "$HERE/build/mini_stats_worker" ] && BIN_DIR="$HERE/build"
[ -f "$HERE/../build/mini_stats_worker" ] && [ ! -f "$BIN_DIR/mini_stats_worker" ] && BIN_DIR="$HERE/../build"
SYS_DIR="$HERE/systemd"
[ -d "$HERE/../systemd" ] && [ ! -d "$SYS_DIR" ] && SYS_DIR="$HERE/../systemd"

[ -f "$BIN_DIR/mini_stats_worker" ] || die "missing $BIN_DIR/mini_stats_worker"
[ -f "$SYS_DIR/mini-stats-worker-persist.service" ] || die "missing $SYS_DIR/mini-stats-worker-persist.service"

if [ -x /lib/ld-linux-armhf.so.3 ]; then
    missing=$(LD_TRACE_LOADED_OBJECTS=1 LD_WARN=yes LD_BIND_NOW=yes \
        LD_LIBRARY_PATH=/usr/local/lib:/usr/lib:/lib \
        /lib/ld-linux-armhf.so.3 "$BIN_DIR/mini_stats_worker" 2>&1 | grep -E 'not found|undefined symbol' || true)
    [ -z "$missing" ] || die "head unit libraries incompatible:\n$missing"
fi

# /var/local is noexec on EntryNav2; keep executable code on /opt.
systemctl stop mini-stats-worker.service 2>/dev/null || true
say "installing worker and service on the executable system partition..."
mount -o remount,rw /
trap 'sync; mount -o remount,ro / || true' EXIT
mkdir -p /opt/mini-stats
cp "$BIN_DIR/mini_stats_worker" /opt/mini-stats/mini_stats_worker.tmp
chmod 0755 /opt/mini-stats/mini_stats_worker.tmp
cmp "$BIN_DIR/mini_stats_worker" /opt/mini-stats/mini_stats_worker.tmp
mv -f /opt/mini-stats/mini_stats_worker.tmp /opt/mini-stats/mini_stats_worker

cp "$SYS_DIR/mini-stats-worker-persist.service" /etc/systemd/system/mini-stats-worker.service
mkdir -p /etc/systemd/system/multi-user.target.wants
ln -sf /etc/systemd/system/mini-stats-worker.service \
    /etc/systemd/system/multi-user.target.wants/mini-stats-worker.service
sync
mount -o remount,ro /
trap - EXIT
grep ' / ' /proc/mounts | grep -q ' ro[, ]' || say "WARN: verify root mount is ro before power-off!"

systemctl daemon-reload
systemctl restart mini-stats-worker.service

if [ -f "$BIN_DIR/MiniStatsApp.tar" ]; then
    say "installing MiniStatsApp native PluginApp..."
    rm -rf /tmp/MiniStatsApp
    tar -xf "$BIN_DIR/MiniStatsApp.tar" -C /tmp
    sh /tmp/MiniStatsApp/install.sh
    rm -rf /tmp/MiniStatsApp
fi

say "persistent installation complete. Reboot head unit to load MiniStatsApp in OnlineServices."
