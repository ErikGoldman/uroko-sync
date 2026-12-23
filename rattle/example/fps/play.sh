#!/bin/sh
# Plays the game in this terminal, which should show 24-bit colours. `play.sh watch` lets a bot play for you.
set -e
cd "$(dirname "$0")/../.."
bazel build //example/fps
size=$(stty size)
saved=$(stty -g)
trap 'stty "$saved"; printf "\033[0m\033[?25h\033[?1049l"' EXIT INT TERM
# Another screen with no cursor. Reads give the keys that were pressed, and don't wait for one.
printf '\033[?1049h\033[?25l'
stty -icanon -echo min 0 time 0
"$(bazel info execution_root 2>/dev/null)/$(bazel cquery --output=files //example/fps 2>/dev/null)" \
    "${1:-play}" "${size#* }" "${size% *}"
