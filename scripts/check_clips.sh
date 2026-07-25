#!/usr/bin/env bash
# Reports the duration of every exported clip.
#
# The number to look at: a clip should be roughly preroll_s + postroll_s long.
# If it is only preroll_s, the post-roll never happened and the clip stops at
# the trigger — showing the run-up but not the event.
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

shopt -s nullglob
files=(clips/*.mp4)

if [[ ${#files[@]} -eq 0 ]]; then
    echo "  no clips in clips/"
    exit 0
fi

printf '\n  %-46s %10s %10s\n' "clip" "duration" "size"
printf '  %s\n' "$(printf -- '-%.0s' {1..70})"

for f in "${files[@]}"; do
    dur="$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$f" 2>/dev/null)"
    dur="$(awk '{printf "%.1fs", $1}' <<< "${dur:-0}")"
    size="$(du -h "$f" | cut -f1)"
    printf '  %-46s %10s %10s\n' "$(basename "$f")" "$dur" "$size"
done
echo
