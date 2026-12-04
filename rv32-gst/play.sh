#!/usr/bin/env bash
set -euo pipefail
if (( $# < 4 )); then
    echo "Usage: $0 RV32_RUNNER CRT_VIEWER GUEST_ELF DOOM_IWAD [doom options...]" >&2
    exit 2
fi
runner=$(realpath -- "$1")
viewer=$(realpath -- "$2")
guest=$(realpath -- "$3")
wad=$(realpath -- "$4")
shift 4
if (( $# == 0 )); then
    set -- -warp 1 1 -skill 2
fi

session=$(mktemp -d "${TMPDIR:-/tmp}/gst-doom-play.XXXXXX")
echo "Doom session $session"
"$runner" --elf "$guest" --wad "$wad" --realtime \
    --cpu "${G4DOOM_CPU_MODE:-interpreter}" --fetch "${G4DOOM_INSTRUCTION_FETCH:-direct}" --gst-rays "${G4DOOM_GST_RAYS:-2048}" \
    --frame "$session/frame.ppm" --first-frame "$session/first.ppm" --keys "$session/keys.sock" \
    --metrics "$session/frames.csv" --report "$session/run.json" -- "$@" \
    > "$session/guest.log" 2>&1 &
runner_pid=$!
viewer_pid=
cleanup() {
    for pid in "$runner_pid" "$viewer_pid"; do
        if [[ -n $pid ]]; then
            kill -TERM "$pid" 2>/dev/null || true
            wait "$pid" 2>/dev/null || true
        fi
    done
}
trap cleanup EXIT
for ((attempt=0; attempt<300; attempt++)); do
    if [[ -s "$session/first.ppm" ]]; then break; fi
    if ! kill -0 "$runner_pid" 2>/dev/null; then
        tail -40 "$session/guest.log" >&2
        exit 1
    fi
    sleep .1
done
if [[ ! -s "$session/first.ppm" ]]; then
    echo "Guest did not render its first frame" >&2
    tail -40 "$session/guest.log" >&2
    exit 1
fi
G4DOOM_DISPLAY_MODE="${G4DOOM_DISPLAY_MODE:-crt}" \
    "$viewer" --frame "$session/frame.ppm" --keys "$session/keys.sock" \
    > "$session/crt.log" 2>&1 &
viewer_pid=$!
# Closing the window or quitting inside the guest ends interactive play.
wait -n "$runner_pid" "$viewer_pid"
cleanup
trap - EXIT
exec "$viewer" --farewell
