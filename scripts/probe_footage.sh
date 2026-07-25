#!/usr/bin/env bash
# Reports the properties of everything in data/test_footage/, and flags the
# things that will make Argus behave oddly.
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

DIR="data/test_footage"

shopt -s nullglob
files=("${DIR}"/*.mp4 "${DIR}"/*.mov "${DIR}"/*.mkv "${DIR}"/*.webm)

if [[ ${#files[@]} -eq 0 ]]; then
    echo "  nothing found in ${DIR}"
    exit 0
fi

printf '\n  %-22s %10s %8s %8s %10s %8s\n' "file" "size" "res" "fps" "duration" "frames"
printf '  %s\n' "$(printf -- '-%.0s' {1..76})"

for f in "${files[@]}"; do
    name="$(basename "$f")"
    size="$(du -h "$f" | cut -f1)"

    info="$(ffprobe -v error -select_streams v:0 \
        -show_entries stream=width,height,r_frame_rate,nb_frames \
        -show_entries format=duration \
        -of default=noprint_wrappers=1:nokey=1 "$f" 2>/dev/null)"

    w=$(echo "$info"   | sed -n 1p)
    h=$(echo "$info"   | sed -n 2p)
    fr=$(echo "$info"  | sed -n 3p)
    nb=$(echo "$info"  | sed -n 4p)
    dur=$(echo "$info" | sed -n 5p)

    fps=$(awk -F/ '{ if ($2 > 0) printf "%.0f", $1/$2; else print "?" }' <<< "$fr")
    dur_s=$(awk '{ printf "%.1f", $1 }' <<< "$dur")

    printf '  %-22s %10s %8s %8s %9ss %8s\n' \
        "$name" "$size" "${w}x${h}" "$fps" "$dur_s" "$nb"

    # --- warnings ---------------------------------------------------------
    if (( $(awk '{print ($1 < 8)}' <<< "$dur_s") )); then
        printf '      \033[0;33mshort:\033[0m %ss — the tracker needs a few frames to confirm a\n' "$dur_s"
        printf '             person, and the temporal rules work over seconds.\n'
    fi
    if [[ "$h" -lt 480 ]]; then
        printf '      \033[0;33mlow resolution:\033[0m people may be too few pixels tall to pose.\n'
    fi

    # Audio present?
    if ! ffprobe -v error -select_streams a:0 -show_entries stream=codec_name \
            -of csv=p=0 "$f" 2>/dev/null | grep -q .; then
        printf '      note: no audio track — the audio branch will stay idle.\n'
    fi
done

echo
