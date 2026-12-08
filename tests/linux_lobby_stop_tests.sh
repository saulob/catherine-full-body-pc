#!/usr/bin/env bash
# tools/build.sh's stop_lobby under its own set -e: a lobby ended by that SIGTERM must not end the test run.
set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/.." && pwd)
eval "$(sed -n '/^lobby_pid=/,/^}$/p;/^stop_lobby()/,/^}$/p' "$repo/tools/build.sh")"
checks=0 failures=0
check() {
    checks=$((checks + 1))
    if ! eval "$2"; then failures=$((failures + 1)); echo "FAIL: $1"; fi
}

sleep 60 &
lobby_pid=$!
stopped=$lobby_pid
stop_lobby
check 'the run continues after stopping the lobby' 'true'
check 'the lobby process is gone' '! kill -0 "$stopped" 2>/dev/null'
check 'the lobby is forgotten' '[[ -z $lobby_pid ]]'
stop_lobby
check 'a second stop is harmless' 'true'

echo "linux lobby stop: $checks checks, $failures failures"
[[ $failures == 0 ]]
