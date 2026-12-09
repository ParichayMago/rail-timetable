#!/bin/sh
# Drives the viewer on a private, throwaway X display and proves the live
# path: a six-minute hold typed into the first service's Hold box replays the
# run with that hold, the clock keeps moving, and the window closes cleanly.
#
# What the window shows is read back from the X server by build/window_probe,
# through GDK, so nothing is needed beyond what the viewer itself is built
# with, plus Xvfb for the display and xdotool for the keyboard.
#
# Exits 0 if every check passed, 1 if one failed, and 77 if there was no way
# to run them.
set -eu
cd "$(dirname "$0")/.."

LIMIT=45 # seconds the display and the viewer may live, whatever happens
LINE=fixtures/line.json

fail() {
    echo "viewer.sh: $1" >&2
    exit 1
}

for tool in Xvfb xdotool; do
    if ! command -v "$tool" >/dev/null; then
        echo "viewer.sh: SKIPPED, the viewer was not checked: there is no $tool to run it with" >&2
        exit 77
    fi
done
[ -x build/window_probe ] && [ -x build/railview ] || fail "build/railview and build/window_probe are not built; run make test-gui"

tmp=$(mktemp -d)
xvfb=
viewer=
cleanup() {
    [ -z "$viewer" ] || kill "$viewer" 2>/dev/null || true
    [ -z "$xvfb" ] || kill "$xvfb" 2>/dev/null || true
    wait 2>/dev/null || true
    rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' INT TERM

timeout "$LIMIT" Xvfb -displayfd 3 -screen 0 1100x900x24 -nolisten tcp 3>"$tmp/display" 2>/dev/null &
xvfb=$!
tries=0
until [ -s "$tmp/display" ]; do
    tries=$((tries + 1))
    [ "$tries" -le 50 ] || fail "Xvfb did not start"
    sleep 0.1
done
DISPLAY=:$(cat "$tmp/display")
export DISPLAY

timeout "$LIMIT" build/railview "$LINE" 2>"$tmp/stderr" &
viewer=$!
wid=$(timeout 10 xdotool search --sync --onlyvisible --name '^Rail timetable' | head -n 1)
[ -n "$wid" ] || fail "the viewer window did not appear"

expect_title() {
    tries=0
    until [ "$(xdotool getwindowname "$wid")" = "$1" ]; do
        tries=$((tries + 1))
        [ "$tries" -le 50 ] || fail "expected the title \"$1\", got \"$(xdotool getwindowname "$wid")\""
        sleep 0.1
    done
}

# Reads the window back and sets clock, waits and late from what it shows,
# taking it to be showing the holds given as arguments.
look() {
    seen=$(build/window_probe "$wid" "$LINE" "$@") || fail "could not read the viewer's window back"
    clock=$(echo "$seen" | sed -n 's/^clock=//p')
    waits=$(echo "$seen" | sed -n 's/^waits=//p')
    late=$(echo "$seen" | sed -n 's/^late=//p')
}

# True if the first number is less than the second.
below() {
    awk -v a="$1" -v b="$2" 'BEGIN { exit !(a + 0 < b + 0) }'
}

# Waits for the clock on show to reach a time, in minutes after midnight.
wait_for_clock() {
    tries=0
    while :; do
        look "$@"
        [ "$clock" != none ] || fail "no time marker is on show in the window"
        target=$wanted
        below "$clock" "$target" || return 0
        tries=$((tries + 1))
        [ "$tries" -le 80 ] || fail "$stalled (the clock on show is at minute $clock, short of $target)"
        sleep 0.1
    done
}

expect_title "Rail timetable — no holds"

# With no holds the run plays from the start and nobody waits or is late.
look
[ "$clock" != none ] || fail "no time marker is on show in the window"
[ "$waits" = none ] && [ "$late" = none ] || fail "the booked run should have no waits or late arrivals"
wanted=$(awk -v c="$clock" 'BEGIN { print c + 4 }')
stalled="the run is not playing when the window opens"
wait_for_clock
before=$clock

# Nothing of a held run is on show yet.
look --hold A1=6
below "$waits" 0.5 && below "$late" 0.5 || fail "the window shows a held run before any hold was typed"

# The first service's Hold box has the focus when the window opens.
xdotool windowfocus "$wid"
sleep 0.5
xdotool type 6
xdotool key Return
expect_title "Rail timetable — A1 held 6 min"

# The run is replayed with the hold: W2's wait at the loop and both late
# arrivals are drawn, and the clock is back near the start.
look --hold A1=6
[ "$clock" != none ] || fail "no time marker is on show after the hold was typed"
below 0.98 "$waits" || fail "the replayed run does not show W2 standing at the loop (only $waits of it is drawn)"
below 0.98 "$late" || fail "the replayed run does not show the late arrivals (only $late of the stripe is drawn)"
below "$clock" "$(awk -v b="$before" 'BEGIN { print b - 1 }')" ||
    fail "the run did not start again when the hold was typed (minute $clock, was $before)"

# And it keeps playing.
wanted=$(awk -v c="$clock" 'BEGIN { print c + 2 }')
stalled="the replayed run is not playing"
wait_for_clock --hold A1=6

xdotool key ctrl+q
tries=0
while xdotool getwindowname "$wid" >/dev/null 2>&1; do
    tries=$((tries + 1))
    [ "$tries" -le 50 ] || fail "the window is still open five seconds after Ctrl+Q"
    sleep 0.1
done
status=0
wait "$viewer" || status=$?
viewer=
[ "$status" -eq 0 ] || fail "the viewer exited with status $status after Ctrl+Q closed its window"
! grep -q CRITICAL "$tmp/stderr" || fail "the viewer complained: $(grep CRITICAL "$tmp/stderr" | head -n 3)"

echo "viewer.sh: all checks passed"
