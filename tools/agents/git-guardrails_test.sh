#!/bin/sh
# Tests for git-guardrails.sh. Run: sh tools/agents/git-guardrails_test.sh
g="$(dirname "$0")/git-guardrails.sh"
fails=0

t() {
    printf '{"session":"mentions --no-verify and git push origin main","tool_input":{"command":"%s"}}' "$2" |
        sh "$g" 2>/dev/null
    rc=$?
    if { [ "$1" = block ] && [ $rc -eq 2 ]; } || { [ "$1" = allow ] && [ $rc -eq 0 ]; }; then
        echo "ok   $1: $2"
    else
        echo "FAIL expected $1 (rc=$rc): $2"
        fails=$((fails + 1))
    fi
}

t allow "git push -u origin chore/sdd-foundation"
t allow "git push origin feat/maintenance"
t allow "git status"
t allow "git commit -m 'docs: x'"
t allow "git branch -d merged"
t allow "git checkout -b feat/x"
t allow "gh api repos/a/b/releases/latest"
t allow "echo push main"
t block "git push origin main"
t block "git push origin HEAD:main"
t block "git status && git push origin main"
t block "git push --force origin chore/x"
t block "git push -f"
t block "git push --force-with-lease"
t block "git reset --hard HEAD~1"
t block "git clean -fd"
t block "git branch -D foo"
t block "git checkout -- ."
t block "git commit --no-verify -m x"

[ $fails -eq 0 ] && echo "all passed" || { echo "$fails failed"; exit 1; }
