#!/bin/sh
# Agent pre-tool hook shared by Kiro and Claude Code (ADR-0015).
# Reads the hook's JSON payload on stdin; exits 2 (block) when the shell
# command would push to main or run a destructive git operation.
# Humans are not affected: this only runs inside agent sessions.

payload=$(cat)

# Inspect only the shell command, never the rest of the payload (session
# context can mention anything). Whitespace is collapsed so flags match
# regardless of spacing.
cmd=$(printf '%s' "$payload" | tr '\n\t' '  ' |
    grep -Eo '"command"[[:space:]]*:[[:space:]]*"([^"\\]|\\.)*"' | head -n 1 |
    sed -E 's/^"command"[[:space:]]*:[[:space:]]*"//; s/"$//' | tr -s ' ')
[ -z "$cmd" ] && exit 0

block() {
    echo "git-guardrails: blocked: $1. Ask the user to run it, or work on a branch and open a PR." >&2
    exit 2
}

has() { printf '%s' "$cmd" | grep -Eq -- "$1"; }

has '(^|[;&|[:space:]])git[[:space:]]+([^;&|]*[[:space:]])?push([[:space:]]|$)' && {
    has 'push[^;&|]*(--force([^-]|$)|--force-with-lease|[[:space:]]-[a-zA-Z]*f)' && block "force push"
    has 'push[^;&|]*([[:space:]:+]main([[:space:];&|]|$)|HEAD:main)' && block "push to main"
    branch=$(git rev-parse --abbrev-ref HEAD 2>/dev/null)
    [ "$branch" = "main" ] && block "push while on main"
}
has 'git[[:space:]]+reset[^;&|]*--hard' && block "git reset --hard"
has 'git[[:space:]]+clean[^;&|]*[[:space:]]-[a-zA-Z]*f' && block "git clean -f"
has 'git[[:space:]]+branch[^;&|]*[[:space:]]-[a-zA-Z]*D' && block "git branch -D"
has 'git[[:space:]]+(checkout|restore)[^;&|]*[[:space:]](--[[:space:]]+)?\.([[:space:];&|]|$)' && block "discarding all working-tree changes"
has 'git[[:space:]]+[^;&|]*--no-verify' && block "skipping git hooks (--no-verify)"

exit 0
