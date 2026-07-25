#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Sweeps inference_workers x inference_threads and reports throughput.
#
# WHY THIS IS NOT OBVIOUS:
#
# The instinct is "use all the cores". But inference threads compete with the
# video decode threads for the same physical cores, and ONNX Runtime's internal
# threading has its own synchronisation cost that grows with thread count. More
# threads inside one inference means each inference finishes sooner; more
# workers means more inferences run at once. Those pull in opposite directions
# and the optimum is a measurement, not a derivation.
#
#   ./scripts/sweep_threads.sh [video] [streams] [seconds]
# ---------------------------------------------------------------------------
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "${REPO_ROOT}"

VIDEO="${1:-data/bench_idle.mp4}"
STREAMS="${2:-4}"
SECONDS_PER="${3:-12}"

BASE_CFG="config/argus.json"
TMP_CFG="config/.sweep.json"

trap 'rm -f "${TMP_CFG}"' EXIT

printf '\n  THREAD ALLOCATION SWEEP\n'
printf '  video: %s   streams: %s   %ss per run\n' "${VIDEO}" "${STREAMS}" "${SECONDS_PER}"
printf '  physical cores: %s   logical: %s\n\n' \
    "$(lscpu | awk -F: '/^Core\(s\) per socket/{gsub(/ /,"",$2); print $2}')" \
    "$(nproc)"

printf '  %-12s %11s %11s %10s %10s\n' "config" "fps total" "fps/stream" "drop%" "detect p50"
printf '  %s\n' "$(printf '=%.0s' {1..60})"

for combo in "1 4" "2 2" "4 1" "4 2" "2 4"; do
    read -r workers threads <<< "${combo}"

    # Rewrite just the two fields, leaving everything else identical.
    sed -e "s/\"inference_workers\": *[0-9]*/\"inference_workers\": ${workers}/" \
        -e "s/\"inference_threads\": *[0-9]*/\"inference_threads\": ${threads}/" \
        "${BASE_CFG}" > "${TMP_CFG}"

    out="$(./build/bin/argus_bench --scale "${VIDEO}" \
              --max "${STREAMS}" --seconds "${SECONDS_PER}" \
              -c "${TMP_CFG}" 2>/dev/null || true)"

    # The last data row is the one at --max streams.
    row="$(echo "${out}" | awk -v s="${STREAMS}" '$1 == s' | tail -1)"

    if [[ -z "${row}" ]]; then
        printf '  %-12s %11s\n' "${workers}x${threads}" "FAILED"
        continue
    fi

    fps_total=$(echo "${row}"  | awk '{print $2}')
    fps_stream=$(echo "${row}" | awk '{print $3}')
    drop=$(echo "${row}"       | awk '{print $8}')
    detect=$(echo "${row}"     | awk '{print $7}')

    printf '  %-12s %11s %11s %10s %10s\n' \
        "${workers}x${threads}" "${fps_total}" "${fps_stream}" "${drop}" "${detect}"
done

printf '\n  Higher fps/stream and lower drop%% is better.\n'
printf '  Put the winner into %s.\n\n' "${BASE_CFG}"
