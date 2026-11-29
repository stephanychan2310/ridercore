#!/bin/sh
# run_all.sh - start / stop / check RiderCore on the QNX target (as root, from the binaries folder).
#   ./run_all.sh start | stop | status | log
# Keep LF line endings.

cd "$(dirname "$0")" || exit 1
LOGDIR=/data/ridercore            # root-owned, not /tmp
LOG=$LOGDIR/ridercore.log
PROCS="sensord crashd recorder clusterd navmedia"

need_root() {
    [ "$(id -u)" = "0" ] || { echo "run_all.sh: run as root (su)"; exit 1; }
}

# `slay -p` exits 0 even when nothing matches, so judge by its output.
is_running() {
    case "$(slay -p "$1" 2>&1)" in
        *Unable*|"") return 1 ;;
        *) return 0 ;;
    esac
}

case "${1:-start}" in
start)
    need_root
    umask 022
    mkdir -p "$LOGDIR" || exit 1
    [ -O "$LOGDIR" ] || { echo "refusing: $LOGDIR is not owned by root"; exit 1; }
    chmod 755 "$LOGDIR"
    [ -L "$LOG" ] && { echo "refusing: $LOG is a symlink"; exit 1; }
    is_running supervisor && { echo "RiderCore is already running (./run_all.sh status)"; exit 0; }
    for p in supervisor $PROCS rcctl ringdump; do [ -f "$p" ] && chmod +x "$p"; done
    for p in $PROCS; do slay "$p" >/dev/null 2>&1; done
    sleep 1
    ./supervisor -c >> "$LOG" 2>&1 &        # -c: dashboard chaos buttons (demo mode)
    sleep 2
    echo "RiderCore started. Log: $LOG   Dashboard: port 8080"
    "$0" status
    ;;
stop)
    need_root
    slay supervisor >/dev/null 2>&1
    sleep 2
    for p in $PROCS; do slay "$p" >/dev/null 2>&1; done
    echo "RiderCore stopped."
    ;;
status)
    for p in supervisor $PROCS; do
        if is_running "$p"; then echo "  $p: running (pid $(slay -p "$p" 2>/dev/null))"; else echo "  $p: stopped"; fi
    done
    [ -e /dev/rider ] && head -4 /dev/rider
    [ -x ./rcctl ] && ./rcctl state
    ;;
log)
    tail -f "$LOG"
    ;;
*)
    echo "usage: $0 [start | stop | status | log]"
    exit 2
    ;;
esac
