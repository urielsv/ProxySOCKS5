#!/bin/sh
# Lab entrypoint. socks5d's access-log drain writes a pipe; tee writes the file
# (ADR-0010). TERM and INT are forwarded so `docker compose down` runs FR-012.

set -eu

: "${LAB_USER:?LAB_USER is required}"
: "${LAB_PASS:?LAB_PASS is required}"
: "${S5MP_USER:?S5MP_USER is required}"
: "${S5MP_PASS:?S5MP_PASS is required}"
: "${LAB_WRAP:=none}"

logdir=/var/log/socks5
mkdir -p "$logdir"
fifo=/tmp/socks5-access.fifo
rm -f "$fifo"
mkfifo "$fifo"
tee -a "$logdir/access.log" <"$fifo" &
tee_pid=$!

case "$LAB_WRAP" in
none) set -- /usr/local/bin/socks5d ;;
gdbserver) set -- gdbserver :2345 /usr/local/bin/socks5d ;;
valgrind) set -- valgrind --error-exitcode=99 --leak-check=full /usr/local/bin/socks5d ;;
*)
    echo "LAB_WRAP must be none, gdbserver or valgrind" >&2
    exit 2
    ;;
esac

# Defaults: SOCKS on 0.0.0.0:1080 and [::]:1080, management on 127.0.0.1:8080.
# The server takes one management address; the monitor shares this namespace.
"$@" -u "$LAB_USER:$LAB_PASS" -a "$S5MP_USER:$S5MP_PASS" >"$fifo" &
child=$!

trap 'kill -s TERM "$child" 2>/dev/null || true' TERM
trap 'kill -s INT "$child" 2>/dev/null || true' INT

status=0
while true; do
    wait "$child" && status=0 || status=$?
    kill -0 "$child" 2>/dev/null || break
done

kill "$tee_pid" 2>/dev/null || true
wait "$tee_pid" 2>/dev/null || true
exit "$status"
