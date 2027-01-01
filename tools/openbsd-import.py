#!/usr/bin/env python3
"""Copy the OpenBSD kernel sources the Wi-Fi drivers build into external/openbsd.

    openbsd-import.py COMMIT     replace external/openbsd/sys with the listed files at COMMIT
    openbsd-import.py --check    compare external/openbsd/sys with the commit it records

Either way the patches in external/openbsd/patches are applied to the files, in the order of their
names, so the tree is OpenBSD's at the commit plus those patches. A patch that no longer applies to
a new commit stops the import, to be brought up to date by hand.

The sources are vendored rather than a submodule: a checkout of the whole tree is 1.9 GB, and on a
case-insensitive file system four of its paths collide, which would leave a submodule permanently
modified. This takes a sparse, blob-filtered clone of the GitHub mirror instead, which fetches only
the listed files. The commit is recorded in external/openbsd/COMMIT. See drivers/wireless.md.
"""

from __future__ import annotations

import argparse
import filecmp
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

MIRROR = "https://github.com/openbsd/src.git"

# Paths under sys/ in the OpenBSD tree. A directory takes every file directly in it.
PATHS = [
    "net80211",
    "crypto/aes.c",
    "crypto/aes.h",
    "crypto/arc4.c",
    "crypto/arc4.h",
    "crypto/cmac.c",
    "crypto/cmac.h",
    "crypto/hmac.c",
    "crypto/hmac.h",
    "crypto/key_wrap.c",
    "crypto/key_wrap.h",
    "crypto/md5.c",
    "crypto/md5.h",
    "crypto/michael.c",
    "crypto/michael.h",
    "crypto/sha1.c",
    "crypto/sha1.h",
    "crypto/sha2.c",
    "crypto/sha2.h",
    "sys/queue.h",
    "sys/tree.h",
    "sys/ioccom.h",
    "sys/sockio.h",
    "sys/errno.h",
    "sys/mbuf.h",
    "kern/subr_tree.c",
    "kern/uipc_mbuf.c",
    "kern/uipc_mbuf2.c",
    "net/ethertypes.h",
    "net/if.h",
    "net/if_arp.h",
    "net/if_dl.h",
    "net/if_llc.h",
    "net/if_media.c",
    "net/if_media.h",
    "net/if_types.h",
    "netinet/if_ether.h",
    "netinet/ip.h",
    "netinet/ip6.h",
    "dev/ic/bwfm.c",
    "dev/ic/bwfmreg.h",
    "dev/ic/bwfmvar.h",
    "dev/pci/if_bwfm_pci.c",
    "dev/pci/if_bwfm_pci.h",
    "dev/pci/if_iwm.c",
    "dev/pci/if_iwmreg.h",
    "dev/pci/if_iwmvar.h",
    # Not built: the base drivers/wireless/iwlmld forks, kept to diff the fork against.
    "dev/pci/if_iwx.c",
    "dev/pci/if_iwxreg.h",
    "dev/pci/if_iwxvar.h",
]

root = Path(__file__).resolve().parent.parent / "external" / "openbsd"


def fetch(commit: str, into: Path) -> Path:
    clone = into / "src"
    subprocess.run(
        ["git", "clone", "--quiet", "--filter=blob:none", "--no-checkout", "--sparse", MIRROR, str(clone)],
        check=True,
    )
    patterns = [f"/sys/{path}/" if "." not in Path(path).name else f"/sys/{path}" for path in PATHS]
    subprocess.run(["git", "-C", str(clone), "sparse-checkout", "set", "--no-cone", *patterns], check=True)
    subprocess.run(["git", "-C", str(clone), "checkout", "--quiet", commit], check=True)
    return clone / "sys"


def listed(sys_root: Path) -> list[Path]:
    files: list[Path] = []
    for path in PATHS:
        source = sys_root / path
        if source.is_dir():
            files += sorted(entry.relative_to(sys_root) for entry in source.iterdir() if entry.is_file())
        elif source.is_file():
            files.append(Path(path))
        else:
            sys.exit(f"{path} is not in the OpenBSD tree")
    return files


def apply_patches(tree: Path) -> None:
    """Applies external/openbsd/patches to `tree`, which holds sys/."""
    for patch in sorted((root / "patches").glob("*.patch")):
        result = subprocess.run(
            ["patch", "--silent", "--forward", "-p1", "-d", str(tree), "-i", str(patch)],
            capture_output=True,
            text=True,
        )
        if result.returncode != 0:
            sys.exit(f"{patch.name} does not apply:\n{result.stdout}{result.stderr}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("commit", nargs="?")
    parser.add_argument("--check", action="store_true")
    arguments = parser.parse_args()

    if arguments.check:
        commit = (root / "COMMIT").read_text().strip()
    elif arguments.commit:
        commit = arguments.commit
    else:
        parser.error("name a commit, or pass --check")

    with tempfile.TemporaryDirectory() as temporary:
        sys_root = fetch(commit, Path(temporary))
        files = listed(sys_root)
        apply_patches(sys_root.parent)

        if arguments.check:
            differing = [
                str(path)
                for path in files
                if not (root / "sys" / path).is_file() or not filecmp.cmp(sys_root / path, root / "sys" / path, False)
            ]
            vendored = {path.relative_to(root / "sys") for path in (root / "sys").rglob("*") if path.is_file()}
            extra = sorted(str(path) for path in vendored - set(files))
            for path in differing:
                print(f"differs from {commit}: {path}")
            for path in extra:
                print(f"not in the list: {path}")
            return 1 if differing or extra else 0

        shutil.rmtree(root / "sys", ignore_errors=True)
        for path in files:
            (root / "sys" / path).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(sys_root / path, root / "sys" / path)
        (root / "COMMIT").write_text(commit + "\n")
        print(f"Copied {len(files)} files at {commit}.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
