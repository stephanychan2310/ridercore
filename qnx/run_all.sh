#!/bin/sh
# run_all.sh - start / stop / check RiderCore on the QNX target (as root, from the binaries folder).
#   ./run_all.sh start | demo | stop | status | log
#   start  normal: no fault-test buttons
#   demo   fault-test buttons on (for the video and judges)
# The dashboard listens on 127.0.0.1:8080 only in both modes. From the host, open an SSH
# tunnel (ssh -N -L 8080:127.0.0.1:8080 qnxuser@<VM-IP>) and browse http://localhost:8080.
# Keep LF line endings.

cd "$(dirname "$0")" || exit 1
LOGDIR=/data/ridercore            # root-only: device key, crash logs, this log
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

status() {
    for p in supervisor $PROCS; do
        if is_running "$p"; then echo "  $p: running (pid $(slay -p "$p" 2>/dev/null))"; else echo "  $p: stopped"; fi
    done
    [ -e /dev/rider ] && head -4 /dev/rider
    [ -x ./rcctl ] && ./rcctl state
}

# $1: what to print once running; the rest goes to the supervisor.
start_all() {
    label=$1
    shift
    need_root
    umask 077                             # the log, crash files and shared memory: root-only
    [ -L "$LOGDIR" ] && { echo "refusing: $LOGDIR is a symlink"; exit 1; }
    mkdir -p "$LOGDIR" || exit 1
    [ -O "$LOGDIR" ] || { echo "refusing: $LOGDIR is not owned by root"; exit 1; }
    chmod 700 "$LOGDIR"
    for f in "$LOGDIR"/*; do              # files only: bin/ and web/ keep their own modes
        [ -f "$f" ] && [ ! -L "$f" ] && chmod 600 "$f"
    done
    [ -L "$LOG" ] && { echo "refusing: $LOG is a symlink"; exit 1; }
    is_running supervisor && { echo "RiderCore is already running (./run_all.sh status)"; exit 0; }
    for p in supervisor $PROCS rcctl ringdump; do [ -f "$p" ] && chmod 700 "$p"; done
    for p in $PROCS; do slay "$p" >/dev/null 2>&1; done
    sleep 1
    # Nothing is running now. Recreate shared memory under umask 077 (0600): shm_open never
    # changes the mode of an object that already exists, e.g. one left at 0644 by an older run.
    rm -f /dev/shmem/rider_ring /dev/shmem/rider_health
    ./supervisor "$@" >> "$LOG" 2>&1 &
    sleep 2
    if ! is_running supervisor; then
        echo "RiderCore did not start. Last log lines:"
        tail -n 15 "$LOG"
        exit 1
    fi
    echo "RiderCore started: $label"
    echo "Dashboard: 127.0.0.1:8080 on this device (from the host: SSH tunnel, then http://localhost:8080)"
    echo "Log: $LOG"
    status
}

case "${1:-start}" in
start)
    start_all "normal mode, fault tests off"
    ;;
demo)
    start_all "DEMO mode, fault tests on" -c
    ;;
stop)
    need_root
    slay supervisor >/dev/null 2>&1
    sleep 2
    for p in $PROCS; do slay "$p" >/dev/null 2>&1; done
    sleep 1
    left=""
    for p in supervisor $PROCS; do is_running "$p" && left="$left $p"; done
    if [ -n "$left" ]; then
        echo "Still running:$left (try ./run_all.sh stop again)"
        exit 1
    fi
    echo "RiderCore stopped."
    ;;
status)
    status
    ;;
log)
    tail -f "$LOG"
    ;;
*)
    echo "usage: $0 [start | demo | stop | status | log]"
    exit 2
    ;;
esac
