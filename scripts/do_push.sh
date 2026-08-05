#!/usr/bin/env bash
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

git add -A
git commit -q -m "chore: add GitHub push helpers" 2>/dev/null || true

echo "=== pushing ==="
git push -u origin main 2>&1 | tail -12

echo
echo "=== remote state ==="
gh repo view utpalsharma1/argus --json name,isPrivate,url,defaultBranchRef,pushedAt 2>/dev/null
echo
echo "  remote commits: $(gh api repos/utpalsharma1/argus/commits --jq 'length' 2>/dev/null || echo '?')"
