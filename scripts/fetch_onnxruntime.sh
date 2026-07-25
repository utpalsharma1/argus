#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Downloads the official prebuilt ONNX Runtime into third_party/.
#
# ONNX Runtime is not in Ubuntu's apt repos, so we grab Microsoft's release
# tarball. We pin an exact version: an inference engine silently changing
# version underneath a latency benchmark would invalidate every number we
# report. See docs/decisions/0005-pinned-dependencies.md
# ---------------------------------------------------------------------------
set -euo pipefail

ORT_VERSION="${ORT_VERSION:-1.20.1}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
VENDOR_DIR="${REPO_ROOT}/third_party"

log() { printf '\033[1;34m==>\033[0m %s\n' "$*"; }

case "$(uname -m)" in
    x86_64)          ORT_ARCH="x64"    ;;
    aarch64|arm64)   ORT_ARCH="aarch64";;
    *) echo "Unsupported architecture: $(uname -m)" >&2; exit 1 ;;
esac

ORT_NAME="onnxruntime-linux-${ORT_ARCH}-${ORT_VERSION}"
ORT_URL="https://github.com/microsoft/onnxruntime/releases/download/v${ORT_VERSION}/${ORT_NAME}.tgz"
ORT_DIR="${VENDOR_DIR}/${ORT_NAME}"

mkdir -p "${VENDOR_DIR}"

if [[ -d "${ORT_DIR}" ]]; then
    log "ONNX Runtime ${ORT_VERSION} already present — skipping download"
else
    log "Downloading ONNX Runtime ${ORT_VERSION} (${ORT_ARCH})"
    curl -fL --progress-bar "${ORT_URL}" -o "${VENDOR_DIR}/${ORT_NAME}.tgz"

    log "Extracting"
    tar -xzf "${VENDOR_DIR}/${ORT_NAME}.tgz" -C "${VENDOR_DIR}"
    rm -f "${VENDOR_DIR}/${ORT_NAME}.tgz"
fi

# Stable path for CMake's FindONNXRuntime.cmake to locate, regardless of version.
ln -sfn "${ORT_NAME}" "${VENDOR_DIR}/onnxruntime"

log "ONNX Runtime ready at third_party/onnxruntime -> ${ORT_NAME}"
ls -1 "${ORT_DIR}/lib" | sed 's/^/    /'

# ---------------------------------------------------------------------------
# nlohmann/json fallback — only used if the apt package is unavailable.
# ---------------------------------------------------------------------------
JSON_VERSION="${JSON_VERSION:-3.11.3}"
JSON_HDR="${VENDOR_DIR}/nlohmann/json.hpp"

if pkg-config --exists nlohmann_json 2>/dev/null \
   || [[ -f /usr/include/nlohmann/json.hpp ]]; then
    log "nlohmann/json provided by the system — skipping vendored copy"
elif [[ -f "${JSON_HDR}" ]]; then
    log "nlohmann/json already vendored — skipping"
else
    log "Vendoring nlohmann/json ${JSON_VERSION}"
    mkdir -p "${VENDOR_DIR}/nlohmann"
    curl -fL --progress-bar \
        "https://github.com/nlohmann/json/releases/download/v${JSON_VERSION}/json.hpp" \
        -o "${JSON_HDR}"
fi
