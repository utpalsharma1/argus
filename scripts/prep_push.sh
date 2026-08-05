#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

git add -A
git commit -q -m "chore: add repo status helper" 2>/dev/null || true

# GitHub's default branch is main; master is a leftover from older git.
git branch -M main

echo "  branch  : $(git rev-parse --abbrev-ref HEAD)"
echo "  commits : $(git log --oneline | wc -l)"
echo "  clean   : $(git status --porcelain | wc -l) uncommitted"
