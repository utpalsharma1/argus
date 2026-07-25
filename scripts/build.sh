#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Configure + build Argus.
#
#   ./scripts/build.sh                 # Release build (default)
#   ./scripts/build.sh debug           # Debug build with symbols
#   ./scripts/build.sh asan            # AddressSanitizer + UBSan build
#   ./scripts/build.sh release clean   # wipe the build dir first
# ---------------------------------------------------------------------------
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

MODE="${1:-release}"
CLEAN="${2:-}"

case "${MODE}" in
    release) BUILD_TYPE=Release        ; EXTRA=(-DARGUS_ASAN=OFF) ; DIR=build ;;
    debug)   BUILD_TYPE=Debug          ; EXTRA=(-DARGUS_ASAN=OFF -DARGUS_NATIVE_ARCH=OFF) ; DIR=build-debug ;;
    asan)    BUILD_TYPE=RelWithDebInfo ; EXTRA=(-DARGUS_ASAN=ON  -DARGUS_NATIVE_ARCH=OFF) ; DIR=build-asan  ;;
    *) echo "usage: $0 [release|debug|asan] [clean]" >&2; exit 1 ;;
esac

BUILD_DIR="${REPO_ROOT}/${DIR}"

if [[ "${CLEAN}" == "clean" ]]; then
    echo "==> Removing ${BUILD_DIR}"
    rm -rf "${BUILD_DIR}"
fi

GENERATOR="Unix Makefiles"
if command -v ninja >/dev/null 2>&1; then
    GENERATOR="Ninja"
fi

cmake -S "${REPO_ROOT}" -B "${BUILD_DIR}" \
      -G "${GENERATOR}" \
      -DCMAKE_BUILD_TYPE="${BUILD_TYPE}" \
      "${EXTRA[@]}"

# Leave one core free so the machine stays usable while compiling.
JOBS="$(( $(nproc) > 1 ? $(nproc) - 1 : 1 ))"
cmake --build "${BUILD_DIR}" --parallel "${JOBS}"

# clangd / VS Code IntelliSense look for this at the repo root.
if [[ -f "${BUILD_DIR}/compile_commands.json" ]]; then
    ln -sf "${DIR}/compile_commands.json" "${REPO_ROOT}/compile_commands.json"
fi

echo
echo "==> Built binaries:"
ls -1 "${BUILD_DIR}/bin" 2>/dev/null | sed 's/^/    /' || echo "    (none)"
echo
