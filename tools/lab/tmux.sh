#!/bin/sh
# ADR-0016, 0006 criterion 48.
set -eu
cd "$(dirname "$0")/../.."
if ! command -v tmux >/dev/null 2>&1; then
    echo "Install tmux to use make lab-tmux." >&2
    exit 1
fi
session=socks5-lab
if ! tmux has-session -t "$session" 2>/dev/null; then
    tmux new-session -d -s "$session" -n lab "docker compose logs -f proxy"
    for service in mocks mockdns loadgen monitor accesslog; do
        tmux split-window -d -t "$session:lab" "docker compose logs -f $service"
        tmux select-layout -t "$session:lab" tiled >/dev/null
    done
    tmux split-window -d -t "$session:lab" "docker compose exec proxy sh"
    tmux select-layout -t "$session:lab" tiled >/dev/null
fi
if [ -n "${TMUX:-}" ]; then
    exec tmux switch-client -t "$session"
fi
exec tmux attach-session -t "$session"
