#!/usr/bin/env python3
"""Refuse a push that would publish a private key, an access token, a file GitHub refuses or warns
about, or any string on a private deny list.

Git runs this as the pre-push hook (.githooks/pre-push; tools/setup-hooks.sh enables it). It reads
every object the push would add that no remote-tracking ref already reaches, whole and as bytes,
binary files included: commits, for their messages and identities; trees, for file names; blobs and
tags.

The deny list is $XDG_CONFIG_HOME/desktopos/push-deny, by default ~/.config/desktopos/push-deny: one
Python regular expression per line, matched without regard to case. Blank lines and lines that start
with # are skipped, and a finding is labeled with the comment above its pattern. The list lives
outside the repository because a tracked list would publish what it guards. Without one, only the
built-in checks run.

A finding names its rule and where it is, never the text it matched, and stops the push. The commits
are not on the remote yet, so amend or rebase them to take it out. When what was found belongs in
the repository, `git push --no-verify` skips the hook.

Usage:
    tools/pushcheck.py <remote> <url>         as the hook, with git's ref lines on standard input
    tools/pushcheck.py --revs <rev-list args> check what those revisions reach, e.g. --revs --all"""

from __future__ import annotations

import os
import re
import subprocess
import sys

# GitHub warns about files larger than 50 MiB and refuses ones larger than 100 MiB.
LARGE = 50 << 20

BUILT_IN = [
    ("a private key", rb"-----BEGIN (?:[A-Z0-9]+ )*PRIVATE KEY(?: BLOCK)?-----"),
    ("a GitHub token", rb"\b(?:gh[pousr]_[A-Za-z0-9]{36,}|github_pat_[A-Za-z0-9_]{50,})"),
    ("an AWS access key", rb"\b(?:AKIA|ASIA)[0-9A-Z]{16}\b"),
    ("a Slack token", rb"\bxox[abposr]-[0-9A-Za-z-]{10,}"),
    ("a Google API key", rb"\bAIza[0-9A-Za-z_-]{35}"),
    ("an Anthropic API key", rb"\bsk-ant-[0-9A-Za-z_-]{20,}"),
    ("a Stripe live key", rb"\b[rs]k_live_[0-9A-Za-z]{20,}"),
]


def deny_list_path() -> str:
    config = os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(config, "desktopos", "push-deny")


def load_rules() -> list[tuple[str, re.Pattern[bytes]]]:
    rules = [(name, re.compile(pattern)) for name, pattern in BUILT_IN]
    path = deny_list_path()
    try:
        with open(path, encoding="utf-8") as file:
            lines = file.read().splitlines()
    except FileNotFoundError:
        print(f"push check: no deny list at {path}; only the built-in checks ran", file=sys.stderr)
        return rules
    label = "the deny list"
    for number, line in enumerate(lines, 1):
        line = line.strip()
        if line.startswith("#"):
            label = line.lstrip("# ") or label
        elif line:
            rules.append((f"{label} (line {number} of {path})", re.compile(line.encode(), re.IGNORECASE)))
    return rules


def git(*args: str, input: bytes | None = None) -> bytes:
    return subprocess.run(["git", *args], input=input, stdout=subprocess.PIPE, check=True).stdout


def exists(oid: str) -> bool:
    return subprocess.run(["git", "cat-file", "-e", oid], stderr=subprocess.DEVNULL).returncode == 0


def hook_revisions() -> list[list[str]]:
    """One rev-list argument list per ref the push updates, each excluding what the remotes have."""
    revisions = []
    for line in sys.stdin.read().splitlines():
        fields = line.split()
        if len(fields) != 4 or set(fields[1]) == {"0"}:
            continue  # a deletion sends nothing
        args = [fields[1]]
        if set(fields[3]) != {"0"} and exists(fields[3]):
            args.append("^" + fields[3])
        revisions.append([*args, "--not", "--remotes"])
    return revisions


def objects(revisions: list[list[str]]) -> dict[str, str]:
    """Maps each object the revisions reach to the path rev-list gives it, if any."""
    paths: dict[str, str] = {}
    for args in revisions:
        for line in git("rev-list", "--objects", *args).decode("utf-8", "replace").splitlines():
            oid, _, path = line.partition(" ")
            paths.setdefault(oid, path)
    return paths


def describe(oid: str, kind: str, path: str, revisions: list[list[str]]) -> str:
    if kind == "commit":
        return f"commit {oid[:10]} ({git('log', '-1', '--format=%s', oid).decode().strip()})"
    where = f"{path or '(no path)'} ({kind} {oid[:10]}"
    if kind == "blob":
        for args in revisions:
            found = git("log", "--no-renames", "--format=%h %s", "--find-object=" + oid, *args).decode().splitlines()
            if found:
                return f"{where}, added by {found[-1]})"
    return where + ")"


def check(revisions: list[list[str]]) -> list[str]:
    rules = load_rules()
    paths = objects(revisions)
    if not paths:
        return []
    listing = git(
        "cat-file", "--batch-check=%(objectname) %(objecttype) %(objectsize)", input="\n".join(paths).encode() + b"\n"
    )
    kinds = {}
    findings = []
    reader = subprocess.Popen(["git", "cat-file", "--batch"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    for line in listing.decode().splitlines():
        oid, kind, size = line.split()
        kinds[oid] = kind
        if int(size) > LARGE:
            findings.append((oid, f"{int(size) / (1 << 20):.1f} MiB, more than GitHub takes without complaint"))
            continue
        reader.stdin.write(oid.encode() + b"\n")
        reader.stdin.flush()
        header = reader.stdout.readline().split()
        data = reader.stdout.read(int(header[2]) + 1)[:-1]
        for name, pattern in rules:
            if pattern.search(data):
                findings.append((oid, name))
    reader.stdin.close()
    reader.wait()
    return [f"{describe(oid, kinds[oid], paths[oid], revisions)}: {name}" for oid, name in findings]


def main() -> int:
    os.chdir(git("rev-parse", "--show-toplevel").decode().strip())
    if sys.argv[1:2] == ["--revs"]:
        revisions, target = [sys.argv[2:]], "what those revisions reach"
    else:
        revisions, target = hook_revisions(), f"the push to {sys.argv[1] if len(sys.argv) > 1 else 'the remote'}"
    findings = check(revisions)
    if not findings:
        return 0
    print(f"push check: found in {target}:", file=sys.stderr)
    for finding in findings:
        print("  " + finding, file=sys.stderr)
    print(
        "Take it out of the unpushed commits by amending or rebasing them; if it belongs in the\n"
        "repository, push with --no-verify. tools/pushcheck.py says what it checks.",
        file=sys.stderr,
    )
    return 1


if __name__ == "__main__":
    sys.exit(main())
