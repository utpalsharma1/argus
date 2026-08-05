#!/usr/bin/env bash
# Prints the repository state. Useful before pushing.
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

echo "=== HISTORY ==="
git log --pretty=format:'%h  %an  %s'
echo
echo
echo "=== SUMMARY ==="
printf '  commits : %s\n' "$(git log --oneline | wc -l)"
printf '  files   : %s\n' "$(git ls-files | wc -l)"
printf '  size    : %s\n' "$(du -sh .git | cut -f1)"
printf '  authors : %s\n' "$(git log --format='%an <%ae>' | sort -u | tr '\n' ' ')"
printf '  branch  : %s\n' "$(git rev-parse --abbrev-ref HEAD)"
printf '  remote  : %s\n' "$(git remote -v | head -1 || echo none)"
echo
echo "=== UNCOMMITTED ==="
git status --porcelain || true
echo "(nothing above means clean)"
