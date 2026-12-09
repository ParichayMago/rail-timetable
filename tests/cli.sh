#!/bin/sh
# Checks what railsim prints and how it exits.
set -eu
cd "$(dirname "$0")/.."

fail() {
    echo "cli.sh: $1" >&2
    exit 1
}

out=$(build/railsim fixtures/line.json --hold A1=6)
echo "$out" | grep -qF 'Mill Loop  arr 08:16  dep 08:22  waits 6 min for A1' ||
    fail "timetable does not show W2 waiting at Mill Loop"
echo "$out" | grep -qF 'W2 waits 6 min at Mill Loop (08:16–08:22) for A1 to clear the Alder–Mill Loop section.' ||
    fail "outcome does not say where W2 waits"

build/railsim fixtures/line.json | grep -qF 'No train has to wait for another.' ||
    fail "booked timetable should run without waits"

status=0
err=$(build/railsim fixtures/line.json --hold 08:10=6 2>&1 >/dev/null) || status=$?
[ "$status" -eq 2 ] || fail "an ambiguous hold should exit 2, got $status"
echo "$err" | grep -qF 'A1 (from Alder), W2 (from West End)' ||
    fail "an ambiguous hold should list the services to choose from"

status=0
build/railsim no-such-line.json 2>/dev/null || status=$?
[ "$status" -eq 1 ] || fail "a missing line file should exit 1, got $status"

echo "cli.sh: all checks passed"
