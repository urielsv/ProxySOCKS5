#!/bin/sh
# FR-012, NFR-022, ADR-0010, ADR-0016.
set -eu

wrap=${LAB_WRAP:-none}
case "$wrap" in
    none|gdbserver|valgrind) ;;
    *) echo "LAB_WRAP must be none, gdbserver or valgrind" >&2; exit 2 ;;
esac

set -- "/src/bin/socks5d" -u "$LAB_USER:$LAB_PASS" -a "$S5MP_USER:$S5MP_PASS"
case "$wrap" in
    gdbserver) set -- gdbserver --no-disable-randomization :2345 "$@" ;;
    valgrind) set -- valgrind --error-exitcode=99 --leak-check=full "$@" ;;
esac

scratch=$(mktemp -d)
fifo="$scratch/access"
trap 'rm -f "$fifo"; rmdir "$scratch"' EXIT
mkfifo "$fifo"
mkdir -p /var/log/socks5
touch /var/log/socks5/access.log
tee -a /var/log/socks5/access.log <"$fifo" &
tee_pid=$!
"$@" >"$fifo" &
proxy_pid=$!

interrupted=0
forward_stop() {
    interrupted=1
    kill -TERM "$proxy_pid" 2>/dev/null || :
}
trap forward_stop INT TERM
while :; do
    interrupted=0
    status=0
    wait "$proxy_pid" || status=$?
    [ "$interrupted" -eq 1 ] || break
done
trap '' INT TERM
if ! wait "$tee_pid" && [ "$status" -eq 0 ]; then
    status=1
fi
exit "$status"
