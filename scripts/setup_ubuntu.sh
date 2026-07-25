#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# One-time development environment setup for Argus on Ubuntu 22.04 / 24.04
# (including WSL2). Safe to re-run.
#
#   ./scripts/setup_ubuntu.sh
# ---------------------------------------------------------------------------
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

log()  { printf '\033[1;34m==>\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m warn:\033[0m %s\n' "$*"; }

if [[ "$(uname -s)" != "Linux" ]]; then
    echo "This script targets Ubuntu/Debian. On Windows, run it inside WSL2." >&2
    exit 1
fi

log "Updating package lists"
sudo apt-get update -qq

log "Installing build toolchain"
sudo apt-get install -y --no-install-recommends \
    build-essential \
    g++ \
    cmake \
    ninja-build \
    pkg-config \
    git \
    curl \
    ca-certificates \
    unzip

log "Installing FFmpeg / libav development headers (video + audio ingest)"
sudo apt-get install -y --no-install-recommends \
    libavformat-dev \
    libavcodec-dev \
    libavutil-dev \
    libswscale-dev \
    libswresample-dev \
    ffmpeg

log "Installing OpenCV development headers (image ops + homography)"
sudo apt-get install -y --no-install-recommends \
    libopencv-dev

log "Installing libcurl (HTTPS alert delivery)"
sudo apt-get install -y --no-install-recommends \
    libcurl4-openssl-dev

log "Installing nlohmann/json (config parsing)"
sudo apt-get install -y --no-install-recommends \
    nlohmann-json3-dev \
    || warn "apt package unavailable — fetch_onnxruntime.sh will vendor it"

log "Installing optional profiling / debugging tools"
sudo apt-get install -y --no-install-recommends \
    gdb \
    linux-tools-common \
    htop \
    || warn "some optional tools unavailable on this distro — continuing"

log "Fetching ONNX Runtime"
"${SCRIPT_DIR}/fetch_onnxruntime.sh"

echo
log "Environment ready."
echo
echo "  Detected CPU:"
lscpu | grep -E '^(Model name|CPU\(s\)|Thread|Core|Socket)' | sed 's/^/    /'
echo
echo "  Instruction sets relevant to quantised inference:"
for flag in avx avx2 avx512f avx512_vnni fma sse4_2; do
    if grep -qw "${flag}" /proc/cpuinfo; then
        printf '    \033[0;32m✓\033[0m %s\n' "${flag}"
    else
        printf '    \033[0;31m✗\033[0m %s\n' "${flag}"
    fi
done
echo
echo "  Next:"
echo "    ./scripts/fetch_models.sh      # download the neural network models"
echo "    ./scripts/build.sh             # configure + compile"
echo
