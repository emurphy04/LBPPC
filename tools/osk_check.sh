#!/usr/bin/env bash
# The on-screen keyboard's scripted in-game check (rexyness/LBPPC#11). It runs the game from a throwaway data folder
# holding a copy of one save, and walks to a level's name field with BB_PAD_FILE presses: the Pod, the Recently
# Edited level, then Pause > Edit Details > the name, as lbp3-pc's t_m2v_name.sh went for lbp3-recompiled. There it
# clears the name, types "osk ok" with the d-pad, Cross and Triangle, and confirms with R2. It passes on the game's
# close line, which never holds the text:
#   Runtime: ImeDialog confirmed, 6 characters, matches LBPPC_OSK_EXPECT: yes
# It also prints the keyboard's open line and its first-frame time ("[osk] keyboard #1 first frame").
#
# UNPROVEN: the route and its waits come from lbp3-recompiled and have never run on LBPPC; its first run is its proof.
# Watch that run and adjust the waits below.
#
#   tools/osk_check.sh <game folder> <savedata folder>
#
# The savedata folder (<user>/savedata) is copied, never changed; its most recently edited level is renamed in the
# copy. Run it with no LBPPC running and the PC idle. It stays offline.
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
game=${1:?usage: tools/osk_check.sh <game folder> <savedata folder>}
save=${2:?usage: tools/osk_check.sh <game folder> <savedata folder>}
data=$(mktemp -d)
pad=$data/pad.txt
log=$data/run.log
mkdir -p "$data/user"
cp -r "$save" "$data/user/savedata"
: > "$pad"

# A button held for `ms` milliseconds, then released for `gap`. Press and release change the file's size, so the
# pad reader sees each one (on Windows it compares whole-second modification times and sizes).
press() { printf '%s' "$1" > "$pad"; sleep "$(awk "BEGIN{print ${2:-120}/1000}")"; : > "$pad"; sleep "${3:-0.15}"; }
times() { local n=$1; shift; for ((i = 0; i < n; ++i)); do press "$@"; done; }

env -u BB_SHADNET_NPID -u LBPPC_NP_USER LBPPC_DATA_DIR="$data" BB_PAD_FILE="$pad" LBPPC_OSK_EXPECT='osk ok' \
    LBPPC_OSK_PLAIN=1 python run.py "$game" > "$log" 2>&1 &
game_pid=$!
trap 'kill "$game_pid" 2>/dev/null || true' EXIT
sleep 40                                    # start-up to the title
press cross; sleep 2; press square; sleep 3 # the Pod, then its Home page
press square; sleep 30                      # Edit Now on the Recently Edited level: it loads
press options; sleep 1.5                    # Pause > Edit Details > the name
times 3 up 250 0.6; press cross 250; sleep 1.5; press right 250; sleep 1
press cross 250; sleep 2                    # the keyboard opens on the name
grep -m1 'ImeDialog opened' "$log" || { echo 'FAIL: no text field opened (the route needs adjusting)'; exit 1; }
press square 6000 0.3                       # held: Backspace repeats until the name is gone
# From "q" (row 1, column 0 of the lower-case page): o s k, space, o k.
times 8 right; press cross
press down; times 7 left; press cross
times 6 right; press cross
press triangle
press up; press right; press cross
press down; press left; press cross
press r2 250; sleep 2
grep -E '\[osk\] keyboard #[0-9]+ first frame' "$log" | head -1 || true
if grep -q 'ImeDialog confirmed, 6 characters, matches LBPPC_OSK_EXPECT: yes' "$log"; then
    echo 'PASS: the level name was typed with the controller'
else
    grep -E 'ImeDialog (confirmed|cancelled|aborted)' "$log" || true
    echo "FAIL: no matching answer (log: $log)"
    exit 1
fi
