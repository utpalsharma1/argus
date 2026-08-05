#!/usr/bin/env bash
# Adds the GitHub remote and pushes. Assumes `gh auth login` has been done.
set -uo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

USER_NAME="${1:-utpalsharma1}"
REPO="${2:-argus}"

echo "=== auth ==="
gh auth status 2>&1 | head -5

echo
echo "=== remote repository ==="
if gh repo view "${USER_NAME}/${REPO}" --json name,isPrivate,defaultBranchRef 2>/dev/null; then
    echo
else
    echo "  ${USER_NAME}/${REPO} not found or not accessible"
    exit 1
fi

echo "=== does it already have commits? ==="
COMMITS="$(gh api "repos/${USER_NAME}/${REPO}/commits" --jq 'length' 2>/dev/null || echo 0)"
echo "  remote commits: ${COMMITS}"

echo
echo "=== wiring the remote ==="
git remote remove origin 2>/dev/null || true
git remote add origin "https://github.com/${USER_NAME}/${REPO}.git"
git remote -v
