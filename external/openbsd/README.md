# OpenBSD kernel sources

OpenBSD's 802.11 stack (`sys/net80211`), the Intel `iwm(4)` driver, and the kernel
pieces they are built with: the cryptography in `sys/crypto`, mbufs
(`kern/uipc_mbuf*.c`), red-black trees (`kern/subr_tree.c`), media selection
(`net/if_media.c`) and the headers that only define structures and constants. They
are compiled unmodified against the compatibility layer in
[drivers/wireless/bsd](../../drivers/wireless/bsd); see
[Wi-Fi](../../drivers/wireless.md). The Intel `iwx(4)` driver is here too but is not
built: it is the base [drivers/wireless/iwlmld](../../drivers/wireless/iwlmld) forks,
kept to diff the fork against.

`sys/` mirrors the layout of OpenBSD's `sys/` directory, at the commit in
[COMMIT](COMMIT) of the GitHub mirror, <https://github.com/openbsd/src>. The files
are copied rather than a submodule: a checkout of the whole tree is 1.9 GB, and four
of its paths differ only in case, which leaves a checkout on a case-insensitive file
system permanently modified.

[tools/openbsd-import.py](../../tools/openbsd-import.py) holds the list of files.
`tools/openbsd-import.py COMMIT` replaces `sys/` with the listed files at another
commit, and `tools/openbsd-import.py --check` reports any file that differs from the
recorded commit, so a local edit cannot go unnoticed. A file this tree needs that
is not listed is added to the list, not copied by hand.

Each file carries its license in its header: the two-clause BSD license (most of
net80211), the ISC license (iwm and newer net80211 files), an MIT license (`aes.c`),
or a public-domain dedication (`sha1.c`). All permit redistribution in source and
binary form with the notices kept.
