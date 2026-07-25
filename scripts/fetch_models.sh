#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Downloads and exports the neural network models Argus needs.
#
# THIS IS THE ONE PLACE PYTHON IS USED, and it is deliberate.
#
# Neural networks are trained in Python — there is no realistic C++ training
# story and pretending otherwise would be dishonest. But training and inference
# are separate concerns. We export once to ONNX, an interchange format, and from
# then on Argus runs the models from C++ with no Python present anywhere.
#
# This is the standard industry split, not a workaround: PyTorch for research,
# ONNX Runtime or TensorRT for deployment.
#
#   ./scripts/fetch_models.sh            FP32 models (works everywhere)
#   ./scripts/fetch_models.sh --quantize also produce INT8 versions
# ---------------------------------------------------------------------------
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
MODEL_DIR="${REPO_ROOT}/models"
VENV_DIR="${REPO_ROOT}/.venv-export"

QUANTIZE=0
if [[ "${1:-}" == "--quantize" ]]; then
    QUANTIZE=1
fi

log()  { printf '\033[1;34m==>\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m warn:\033[0m %s\n' "$*"; }

mkdir -p "${MODEL_DIR}"

if [[ -f "${MODEL_DIR}/yolov8n.onnx" && -f "${MODEL_DIR}/yolov8n-pose.onnx" ]]; then
    log "Models already present:"
    ls -lh "${MODEL_DIR}"/*.onnx | sed 's/^/    /'
    if [[ "${QUANTIZE}" -eq 0 ]]; then
        exit 0
    fi
fi

# ---------------------------------------------------------------------------
# Python environment
#
# Kept in a throwaway venv so nothing is installed system-wide. It is only
# needed to produce the .onnx files; delete it afterwards if you like — Argus
# never touches it at runtime.
# ---------------------------------------------------------------------------
if ! command -v python3 >/dev/null 2>&1; then
    echo "python3 is required for the one-time model export." >&2
    echo "  sudo apt install python3 python3-venv python3-pip" >&2
    exit 1
fi

if [[ ! -d "${VENV_DIR}" ]]; then
    log "Creating export virtualenv (one-time, ~2.5 GB — it downloads PyTorch)"
    python3 -m venv "${VENV_DIR}"
fi

# shellcheck disable=SC1091
source "${VENV_DIR}/bin/activate"

log "Installing export tooling"
pip install --quiet --upgrade pip
pip install --quiet "ultralytics>=8.1" "onnx>=1.15" "onnxruntime>=1.17"

# ---------------------------------------------------------------------------
# Export
# ---------------------------------------------------------------------------
log "Exporting YOLOv8n (detection) and YOLOv8n-pose to ONNX"

python3 - "$MODEL_DIR" <<'PYTHON'
import sys
from pathlib import Path
from ultralytics import YOLO

model_dir = Path(sys.argv[1])

# opset 12 is the sweet spot: new enough for every operator YOLOv8 uses, old
# enough that every ONNX Runtime version in the wild supports it.
#
# simplify=True folds constants and removes no-op nodes, which measurably
# speeds up CPU inference.
#
# dynamic=False pins the input shape. A fixed shape lets ONNX Runtime plan its
# memory once at load time instead of re-planning per inference — worth several
# percent, and we always feed the same size anyway.
EXPORTS = [
    ("yolov8n.pt",      416, "yolov8n.onnx"),
    ("yolov8n-pose.pt", 256, "yolov8n-pose.onnx"),
]

for weights, imgsz, out_name in EXPORTS:
    print(f"\n  exporting {weights} at {imgsz}px ...")
    model = YOLO(weights)
    path = model.export(
        format="onnx",
        imgsz=imgsz,
        opset=12,
        simplify=True,
        dynamic=False,
    )
    target = model_dir / out_name
    Path(path).replace(target)
    print(f"  -> {target}")
PYTHON

# The .pt weights are downloaded into the working directory; they are only
# needed for the export itself.
rm -f "${REPO_ROOT}"/yolov8n.pt "${REPO_ROOT}"/yolov8n-pose.pt 2>/dev/null || true

# ---------------------------------------------------------------------------
# Optional INT8 quantization
# ---------------------------------------------------------------------------
if [[ "${QUANTIZE}" -eq 1 ]]; then
    log "Producing INT8 quantized models"
    warn "Dynamic quantization mainly accelerates MatMul layers. YOLO is"
    warn "convolution-heavy, so expect a modest gain — benchmark both and keep"
    warn "whichever actually wins on YOUR machine. Do not assume."

    python3 - "$MODEL_DIR" <<'PYTHON'
import sys
from pathlib import Path
from onnxruntime.quantization import quantize_dynamic, QuantType

model_dir = Path(sys.argv[1])

for name in ["yolov8n.onnx", "yolov8n-pose.onnx"]:
    src = model_dir / name
    if not src.exists():
        continue
    dst = model_dir / name.replace(".onnx", "-int8.onnx")
    print(f"  quantizing {src.name} ...")
    quantize_dynamic(
        model_input=str(src),
        model_output=str(dst),
        weight_type=QuantType.QUInt8,
    )
    print(f"  -> {dst}  ({dst.stat().st_size / 1e6:.1f} MB "
          f"vs {src.stat().st_size / 1e6:.1f} MB)")
PYTHON

    echo
    log "To use the quantized models, set in config/argus.json:"
    echo '      "detector": { "model_path": "models/yolov8n-int8.onnx" }'
    echo
    log "Then compare honestly:"
    echo "      ./build/bin/argus_bench --micro"
fi

deactivate

echo
log "Models ready:"
ls -lh "${MODEL_DIR}"/*.onnx 2>/dev/null | sed 's/^/    /'
echo
echo "  The export virtualenv is no longer needed at runtime. Remove it with:"
echo "      rm -rf ${VENV_DIR}"
echo
