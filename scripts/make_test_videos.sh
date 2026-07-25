#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Generates synthetic benchmark clips.
#
# Two videos, deliberately, because together they measure the single most
# important property of the pipeline: what the cascade actually saves.
#
#   bench_busy.mp4   Continuous full-frame motion. The motion gate passes
#                    essentially every frame, so the detector runs on all of
#                    them. This is the WORST CASE and the honest number to
#                    quote for "how many cameras can this machine handle if
#                    every scene is chaotic".
#
#   bench_idle.mp4   A static scene with a figure crossing for ~3 s out of
#                    every 10. This is far closer to what real CCTV looks like,
#                    and the gap between the two runs is the cascade's value
#                    expressed as a measurement rather than an argument.
#
# Both carry an audio track, so the audio branch is exercised too, and both use
# a 1-second keyframe interval (-g 25) so the pre-roll buffer always contains a
# keyframe to start a clip from.
#
# These are synthetic: they measure THROUGHPUT honestly and say nothing about
# detection ACCURACY. For accuracy, use real footage.
# ---------------------------------------------------------------------------
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
DATA_DIR="${REPO_ROOT}/data"

DURATION="${DURATION:-30}"
WIDTH=1280
HEIGHT=720
FPS=25

log() { printf '\033[1;34m==>\033[0m %s\n' "$*"; }

mkdir -p "${DATA_DIR}"

# ---------------------------------------------------------------------------
# Worst case: continuous motion everywhere
# ---------------------------------------------------------------------------
log "Generating bench_busy.mp4 (continuous motion, worst case)"
ffmpeg -y -loglevel error \
    -f lavfi -i "testsrc2=size=${WIDTH}x${HEIGHT}:rate=${FPS}:duration=${DURATION}" \
    -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=${DURATION}" \
    -c:v libx264 -preset veryfast -g ${FPS} -pix_fmt yuv420p \
    -c:a aac -b:a 64k -shortest \
    "${DATA_DIR}/bench_busy.mp4"

# ---------------------------------------------------------------------------
# Realistic: mostly static, a figure crosses periodically
#
# The drawbox x-expression places the figure off-screen (-500) except during
# seconds 3-6 of each 10-second cycle, when it walks left to right. That gives
# roughly a 30% duty cycle of motion, which is generous compared to real
# overnight CCTV but keeps the clip short enough to iterate on.
# ---------------------------------------------------------------------------
log "Generating bench_idle.mp4 (mostly static, periodic motion)"

FIGURE_X="if(between(mod(t,10),3,6),150+280*(mod(t,10)-3),-500)"

ffmpeg -y -loglevel error \
    -f lavfi -i "color=c=0x303840:size=${WIDTH}x${HEIGHT}:rate=${FPS}:duration=${DURATION}" \
    -f lavfi -i "sine=frequency=200:sample_rate=48000:duration=${DURATION}" \
    -vf "drawbox=x=0:y=560:w=${WIDTH}:h=160:color=0x252b33:t=fill,\
drawbox=x='${FIGURE_X}':y=380:w=70:h=180:color=0xd0c8b8:t=fill,\
drawbox=x='${FIGURE_X}':y=340:w=40:h=45:color=0xc8bfae:t=fill" \
    -c:v libx264 -preset veryfast -g ${FPS} -pix_fmt yuv420p \
    -c:a aac -b:a 64k -shortest \
    "${DATA_DIR}/bench_idle.mp4"

echo
log "Done:"
ls -lh "${DATA_DIR}"/*.mp4 | sed 's/^/    /'
echo
for f in bench_busy bench_idle; do
    printf '    %-16s ' "${f}.mp4"
    ffprobe -v error -select_streams v:0 \
        -show_entries stream=width,height,r_frame_rate,nb_frames \
        -of csv=p=0 "${DATA_DIR}/${f}.mp4"
done
echo
