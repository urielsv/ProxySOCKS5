#!/bin/sh
# Tiled view of a running lab (0006 criterion 48).

set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$ROOT"

if ! command -v tmux >/dev/null 2>&1; then
    echo "tmux is required for make lab-tmux. Install it with apt install tmux, or brew install tmux." >&2
    exit 1
fi

if tmux has-session -t socks5-lab 2>/dev/null; then
    exec tmux attach-session -t socks5-lab
fi

tmux new-session -d -s socks5-lab -n lab "docker compose logs -f proxy"
tmux split-window -t socks5-lab "docker compose logs -f mocks"
tmux split-window -t socks5-lab "docker compose logs -f mockdns"
tmux split-window -t socks5-lab "docker compose logs -f loadgen"
tmux split-window -t socks5-lab "docker compose attach monitor"
tmux split-window -t socks5-lab "docker compose logs -f accesslog"
tmux split-window -t socks5-lab "docker compose exec proxy sh"
tmux select-layout -t socks5-lab tiled
exec tmux attach-session -t socks5-lab
