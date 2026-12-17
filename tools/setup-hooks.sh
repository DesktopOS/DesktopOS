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
#   After this, tools/format.py runs over staged files on every commit, and
#   tools/pushcheck.py over what each push would publish.
#############################################################
set -e

root=$(git rev-parse --show-toplevel)
git -C "$root" config core.hooksPath .githooks

# The bulk reformat would otherwise sit on top of every line in the tree and
# make `git blame` useless. Both settings live in .git/config, which is not
# version controlled, which is why this script exists at all.
git -C "$root" config blame.ignoreRevsFile .git-blame-ignore-revs

echo "hooks: core.hooksPath -> .githooks"
echo "hooks: blame.ignoreRevsFile -> .git-blame-ignore-revs"
echo "hooks: staged files will be formatted on commit (bypass with --no-verify)"
echo "hooks: pushes will be checked for keys, tokens and large files (bypass with --no-verify)"

missing=""
for tool in clang-format ruff meson; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        if [ "$tool" = clang-format ] && { [ -x "$root/build/toolchain/install/bin/clang-format" ] || [ -x /opt/homebrew/opt/llvm/bin/clang-format ]; }; then
            continue    # found via the fallback search in tools/format.py
        fi
        missing="$missing $tool"
    fi
done

if [ -n "$missing" ]; then
    echo
    echo "hooks: WARNING -- not on PATH:$missing"
    echo "hooks: README.md#build-it lists what to install; ruff can be in .venv, and the toolchain has clang-format"
fi
