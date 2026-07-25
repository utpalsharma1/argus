#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Turns a Markdown doc into a print-ready PDF.
#
#   ./scripts/make_pdf.sh docs/STUDY_GUIDE.md "Argus — Study Guide" "subtitle"
#
# Two stages, and neither needs anything installed in Linux:
#
#   1. Markdown -> styled HTML, via scripts/md_to_html.py (standard library
#      only — no pandoc, no LaTeX).
#   2. HTML -> PDF, using the Microsoft Edge that already ships with Windows,
#      driven headlessly from WSL.
#
# Using the browser as the PDF engine is deliberate: it is already present, it
# has the best CSS support of anything available, and it means the print layout
# is exactly what you would see previewing the HTML.
# ---------------------------------------------------------------------------
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

SRC="${1:-docs/STUDY_GUIDE.md}"
TITLE="${2:-Argus}"
SUBTITLE="${3:-}"

if [[ ! -f "${SRC}" ]]; then
    echo "no such file: ${SRC}" >&2
    exit 1
fi

BASE="$(basename "${SRC}" .md)"
mkdir -p docs/pdf

echo "==> Markdown -> HTML"
python3 scripts/md_to_html.py "${SRC}" "docs/pdf/${BASE}.html" "${TITLE}" "${SUBTITLE}"

# Edge cannot read \\wsl.localhost paths reliably, so stage the HTML on the
# Windows side first.
WIN_TMP="$(cmd.exe /c "echo %TEMP%" 2>/dev/null | tr -d '\r')"
WIN_DOCS="$(cmd.exe /c "echo %USERPROFILE%\\Documents" 2>/dev/null | tr -d '\r')"

TMP_LINUX="$(wslpath -u "${WIN_TMP}")/argus_${BASE}.html"
OUT_WIN="${WIN_DOCS}\\Argus_${BASE}.pdf"

cp "docs/pdf/${BASE}.html" "${TMP_LINUX}"

echo "==> HTML -> PDF (via Edge)"
EDGE="/mnt/c/Program Files (x86)/Microsoft/Edge/Application/msedge.exe"
[[ -f "${EDGE}" ]] || EDGE="/mnt/c/Program Files/Microsoft/Edge/Application/msedge.exe"

if [[ ! -f "${EDGE}" ]]; then
    echo "Edge not found — open docs/pdf/${BASE}.html in any browser and print to PDF." >&2
    exit 1
fi

"${EDGE}" --headless --disable-gpu --no-pdf-header-footer \
          --print-to-pdf="${OUT_WIN}" \
          "file:///${WIN_TMP//\\//}/argus_${BASE}.html" >/dev/null 2>&1 || true

sleep 4
rm -f "${TMP_LINUX}"

echo
echo "  PDF written to your Windows Documents folder:"
echo "      Argus_${BASE}.pdf"
echo
