# OpenBSD kernel sources

OpenBSD's 802.11 stack (`sys/net80211`), the Intel `iwm(4)` and Broadcom `bwfm(4)` drivers, and the kernel
pieces they are built with: the cryptography in `sys/crypto`, mbufs
(`kern/uipc_mbuf*.c`), red-black trees (`kern/subr_tree.c`), media selection
(`net/if_media.c`) and the headers that only define structures and constants. They
are compiled against the compatibility layer in
[drivers/wireless/bsd](../../drivers/wireless/bsd); see
[Wi-Fi](../../drivers/wireless.md). They are unmodified but for the patches in
[patches](patches), small changes to `iwm(4)` and `bwfm(4)` described in
[iwm's patches](../../drivers/wireless.md#iwms-patches) and
[bwfm's patches](../../drivers/wireless.md#bwfms-patches). The Intel `iwx(4)` driver is here too but is not
built: it is the base [drivers/wireless/iwlmld](../../drivers/wireless/iwlmld) forks,
kept to diff the fork against.

`sys/` mirrors the layout of OpenBSD's `sys/` directory, at the commit in
[COMMIT](COMMIT) of the GitHub mirror, <https://github.com/openbsd/src>. The files
are copied rather than a submodule: a checkout of the whole tree is 1.9 GB, and four
of its paths differ only in case, which leaves a checkout on a case-insensitive file
system permanently modified.

[tools/openbsd-import.py](../../tools/openbsd-import.py) holds the list of files.
`tools/openbsd-import.py COMMIT` replaces `sys/` with the listed files at another
commit and applies the patches, in the order of their names, stopping at one that no
longer applies; `tools/openbsd-import.py --check` reports any file that differs from
the recorded commit with the patches applied, so a local edit outside them cannot go
unnoticed. A change to an OpenBSD file is made as a patch here and marked
`DesktopOS:` in the source. A file this tree needs that
is not listed is added to the list, not copied by hand.

Each file carries its license in its header: the two-clause BSD license (most of
net80211), the ISC license (iwm, bwfm and newer net80211 files), an MIT license (`aes.c`),
a public-domain dedication (`sha1.c`), or a BSD license with an advertising clause:
`uipc_mbuf.c`'s notice from the US Naval Research Laboratory asks that advertising
mentioning the software's features or use acknowledge the University of California,
Berkeley and the Laboratory, and `if_media.c` and `if_media.h` ask the same for
Jonathan Stone and Jason R. Thorpe. All permit redistribution in source and binary
form with the notices kept.
