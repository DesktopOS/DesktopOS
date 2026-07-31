#!/bin/sh
#############################################################
#   Desktop Operating System
#
#   Enable the repository's git hooks in this clone.
#
#   core.hooksPath lives in .git/config, which is not version controlled, so
#   every clone has to opt in once:
#
#       tools/setup-hooks.sh
#
#   After this, tools/format.py runs over staged files on every commit.
#############################################################
set -e

root=$(git rev-parse --show-toplevel)
git -C "$root" config core.hooksPath .githooks

echo "hooks: core.hooksPath -> .githooks"
echo "hooks: staged files will be formatted on commit (bypass with --no-verify)"

missing=""
for tool in clang-format ruff meson; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        if [ "$tool" = clang-format ] && [ -x /opt/homebrew/opt/llvm/bin/clang-format ]; then
            continue    # found via the fallback search in tools/format.py
        fi
        missing="$missing $tool"
    fi
done

if [ -n "$missing" ]; then
    echo
    echo "hooks: WARNING -- not on PATH:$missing"
    echo "hooks: install with: brew install llvm ruff meson"
fi
