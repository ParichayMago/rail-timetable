#!/bin/sh
# Drives the viewer on a private, throwaway X display: types a six-minute hold
# for the first service, then checks the window took it, keeps animating, and
# closes cleanly.
set -eu
cd "$(dirname "$0")/.."

LIMIT=45 # seconds the display and the viewer may live, whatever happens

fail() {
    echo "viewer.sh: $1" >&2
    exit 1
}

for tool in Xvfb xdotool scrot; do
    command -v "$tool" >/dev/null || fail "needs $tool"
done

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

timeout "$LIMIT" build/railview fixtures/line.json &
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

expect_title "Rail timetable — no holds"

# The first service's hold box has the focus when the window opens.
xdotool windowfocus "$wid"
sleep 0.5
xdotool type 6
xdotool key Return
expect_title "Rail timetable — A1 held 6 min"

scrot "$tmp/frame1.png"
sleep 1
scrot "$tmp/frame2.png"
! cmp -s "$tmp/frame1.png" "$tmp/frame2.png" || fail "the picture is not moving while playing"

xdotool key ctrl+q
status=0
wait "$viewer" || status=$?
viewer=
[ "$status" -eq 0 ] || fail "the viewer exited with status $status on Ctrl+Q"

echo "viewer.sh: all checks passed"
