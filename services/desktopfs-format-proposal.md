# Desktopfs version 3 (proposal)

This is a proposal, built in part. [storage.md](storage.md) describes desktopfs as it is, version
3: the layout of [pointers](#pointers), [object headers](#object-headers), [the
checkpoint](#the-checkpoint), [feature bits](#feature-bits), [roots at both
ends](#roots-at-both-ends), [snapshot records](#snapshot-records) and the intent log's record kind;
exact births and the header's generations; the object map; the kept list, commits that fail
cleanly and checked fills ([Nothing leaks](#nothing-leaks)); [sealed volumes](#sealed-volumes)
checked on every read; and [compression](#compression) a chunk at a time, written by the host. The
first two phases are therefore done. Everything else here is proposed. Every existing volume is refused under a new version and has to be formatted again, so
this plans one breaking change. It covers everything now planned that needs room on the volume, so
later features only start using that room. It also plans the features themselves:

- redundancy and a repair tool;
- commits that fail cleanly;
- snapshots that can be mounted and reverted to;
- safe saves through an exchange of contents;
- clones;
- send and receive for backups;
- sealed volumes checked on every read;
- compression of writable files.

It also carries the format parts of [volume encryption](encryption-proposal.md).

## In brief

- **One reformat.** The new layout lands at once: pointers, object headers, the checkpoint, and
  copies of the volume's roots at both ends. Every desktopfs volume is formatted again once. Each
  later feature is switched on per volume by a feature bit, and a build that lacks the feature
  refuses the volume, so no feature needs a second reformat.
- **Pointers keep their 32 bytes but use all of them.** Each pointer holds:
  - a 128-bit check;
  - the key generation that encryption needs;
  - flags for mirroring and compression.

  The same check field holds a fast hash on a writable volume and a cryptographic hash on a sealed
  one, and leaves room for a MAC when encryption is authenticated.
- **Nothing important has one copy.** The superblock, checkpoints and key area sit at both ends of
  the volume. Metadata is written twice, all but the nodes that name file data. A scrub and a
  repair tool find damage, fix what has a good copy, and reclaim anything leaked.
- **Sealed volumes become a hash tree checked on every read**, as macOS's signed system volume and
  Linux's dm-verity are. Mounting reads two blocks rather than the whole volume, and a block changed
  after mount is caught when it is read.
- **Compression moves into the tree, a chunk at a time**, so compressed files can be written. The
  system volume stays LZ4. Writable volumes compress nothing unless measurements show it makes them
  faster.
- **Exchange, clones, snapshot mounting, reverting, and send and receive** are operations on the
  same copy-on-write tree, and need only a few fields in headers and snapshot records.

## What changes on the volume

### Pointers

A pointer is still 32 bytes, so a node still holds 128 of them and each tree level still multiplies
capacity by 128. Its fields are narrower, which makes room for the rest:

| Bytes | Field |
|---|---|
| 0–5 | Block number, 48 bits: up to 1 EiB at 4 KiB a block |
| 6–7 | Flags: whether the block has a [mirror](#mirrored-metadata), and for the first block of a [compressed chunk](#compression), the algorithm and how many blocks the chunk occupies |
| 8–13 | Birth, 48 bits: the generation of the commit that first published the block, out of 2.8 × 10^14 |
| 14–15 | The [key generation](encryption-proposal.md#pointers-and-checkpoints) the block is encrypted under; 0 means the block is stored in the clear |
| 16–31 | Check, 128 bits |

The check depends on the volume, and the superblock names its algorithm:

| Volume | Check |
|---|---|
| Writable | XXH3-128 of the block's plaintext |
| Sealed | SHA-256 of the block, truncated to 128 bits ([Sealed volumes](#sealed-volumes)) |
| Encrypted and authenticated, [later](encryption-proposal.md#later) | A MAC under a key from the volume's key |

Every read checks the block against its pointer. That includes page fills, which do not check today:
`Format::extent` gives the library a block and a length, not a hash, so a damaged data block reaches
a program unnoticed. A fill already passes the blocks it read through DesktopFs on their way to
`pagerSupplyPages`, which is also where encryption decrypts them. Checking them there costs one hash
over each block read.

**Births become exact.** Today a block's birth is the generation the next commit had when the block
was taken, which can be earlier than the commit that first names it. That only delays reuse
([storage.md](storage.md#snapshots)), but [send](#send-and-receive) and [reverting](#snapshots) need
to know exactly which checkpoints can name a block. So the commit that publishes a block stamps its
birth, and a block no commit has published has none and is freed at once when dropped. A failed
commit stamps nothing, so its retry gives the right generation.

### Object headers

Headers grow from 64 to 128 bytes, so a table block holds 32 rather than 64:

| Bytes | Field |
|---|---|
| 0 | Type |
| 1 | Tree depth |
| 2–3 | Flags, reserved |
| 4–5 | Mode (07777), always stored |
| 6–7 | Reserved |
| 8–15 | Length |
| 16–23 | Modified, in nanoseconds since the epoch, signed |
| 24–31 | Created, the same |
| 32–39 | **Born**: the generation of the commit that first published the object |
| 40–47 | **Parent**: the directory that names it |
| 48–55 | **Contents**: the generation of the commit that last changed its bytes |
| 56–63 | **Changed**: the generation of the commit that last changed anything in it |
| 64–71 | **Grafted**: the generation of the commit that last gave it another file's tree, by an exchange or a clone |
| 72–103 | Root pointer |
| 104–127 | Reserved |

- **Born** makes the number and the birth together a file's identity for as long as the volume
  lasts. Today's numbers are reused, so an inode names a file only while that file exists
  ([storage.md](storage.md#desktopfs-layout)). Snapshots, received volumes and anything that
  remembers a file across a removal need the pair.
- **Parent** works because there are no hard links, so every object has exactly one name. It gives
  an object's path without a search, lets repair put back objects whose directory block was lost,
  and answers `..`. A move rewrites the moved object's slot along with both directories, in the same
  step.
- **Contents** is what `File.version` answers ([storage.md](storage.md#file-versions)). Today it is
  the root pointer's birth, which an exchange could move backward.
- **Changed** and **Grafted** let [send](#send-and-receive) find what changed between two snapshots.
- **Mode** is always written. The legacy executable and read-only flags, `kLegacyMode`, and the flag
  saying whether a mode is present are gone.
- The `stored` length and the compressed flag are gone with the compressed stream
  ([Compression](#compression)).

Times move to nanoseconds because `utimensat`, `make` and `rsync` can use them. The library's
`Entry` still carries seconds until its API changes.

### The checkpoint

A checkpoint is one block. Its first bytes are always stored in the clear: the generation, the key
generation of the rest, and a check over the block. The clear part lets a mount choose the newest
checkpoint before decrypting anything. The rest holds:

- the time, the feature bits, the next object number, the count of blocks in use, and flags;
- the first block of the [intent log](storage.md#the-intent-log), as a field of its own;
- the headers of the volume's own structures:

| Structure | Holds |
|---|---|
| Object table | The objects' headers, as now |
| **Object map** | A bit for each object number in use, so a mount reads this rather than the whole table to find free numbers |
| Free map | A bit for each block, as now |
| Snapshot table | The [snapshot records](#snapshots) |
| Dead list | The live volume's, as now |
| **Shared blocks** | Runs of blocks that more than one file names, with how many more ([Clones](#clones)) |
| **Kept list** | Blocks held by orphans that a snapshot may also hold ([Nothing leaks](#nothing-leaks)) |

The checkpoint also holds the progress of an [encryption
conversion](encryption-proposal.md#turning-encryption-on-and-off), and on a
[replica](#send-and-receive), the identity of the volume it copies.

Today a volume with many files pays at mount for the highest object number in use. The laptop's user
volume holds Chromium's cache, so its numbers run to tens of thousands. With 128-byte headers the
table doubles, and the object map keeps the mount cheap anyway.

### Feature bits

The checkpoint's feature bits record what the volume uses, for example:

- encryption;
- mirrored metadata;
- compression with LZ4 or with zstd;
- shared blocks;
- authenticated checks;
- being a replica.

A build mounts no volume with a bit it does not know. The commit that first uses a feature sets its
bit.

This is what lets later phases add features without another version. It also keeps [falling
back](../kernel/boot.md#falling-back) safe. A fallback boots the previous build's system with the
same user volume. If the volume uses a feature that build lacks, the build refuses to mount it
rather than misreading it.

### Roots at both ends

The superblock, the four checkpoint slots and the encryption key area form a root area. It is at
both the start and the end of the volume.

- **The superblock** is written to both. A mount whose block 0 fails its checksum reads the end
  copy, found from the partition's length. Every writable volume fills its partition. A sealed
  volume in a larger partition does not, and is written again rather than repaired.
- **Each commit** writes its checkpoint to the same slot at both ends, before the same barrier. A
  mount takes the highest generation that checks among all eight slots. The four slots still survive
  a torn write. The copies at the far end survive a bad sector.
- **The key area** is written at the start, flushed, then written at the end and flushed. Each copy
  is always whole, and a mount takes the newest copy that checks.

Growing a volume, as `mkdesktopfs.py --grow` does, writes the new end's root area before the
superblock names the new length.

Today block 0 has one copy, and slots 1 to 4 sit beside it. A slot that goes bad sends a mount to an
older generation, whose tree names blocks the newer one freed, which may since hold other data.

### Snapshot records

A snapshot record grows to 1 KiB. Besides the generation, time, table and dead list, it holds:

- **a name**, any valid file name;
- **a UUID**, which names the snapshot across volumes for send and receive;
- **a kind**: taken by a person, automatic, or received;
- **the source snapshot's UUID**, for a received snapshot;
- **the blocks only it holds**, kept current as dead lists merge, so the volume can say what
  forgetting it would free.

The object map is one of the volume's own structures, which no snapshot keeps, so
[reverting](#snapshots) makes it again from the snapshot's table.

### The intent log

Each record starts with a kind. Version 3 defines one, a file's data and length, which is today's
record. Later kinds record namespace changes ([Safe saves](#safe-saves-exchange-and-drafts)). Old
volumes never hold them, so adding one changes no version, but it needs a feature bit so an older
build does not replay past it.

## Features

### Mirrored metadata

Metadata is written twice:

- the volume's own structures;
- directories;
- link targets;
- every tree's nodes but the lowest.

A file's lowest nodes, the ones that name its data blocks, keep one copy, as ZFS's
`redundant_metadata=most` does. They are nearly all of a tree's nodes, and most of what a commit
rewrites for a file changed in place, such as a database, so mirroring them would double most of a
commit's writes. Losing one loses at most 512 KiB of one file, which the scrub reports and a backup
restores. Everything that would lose a directory, many files or the volume has two copies.

The second copy goes to the block's **partner**, `block XOR D`, where `D` is a power of two fixed at
format time and recorded in the superblock. It is 512 MiB on volumes of 2 GiB and more, and on
smaller ones the largest power of two no more than a quarter of the volume.

- **The allocator takes pairs** whose two blocks are both free. When none is free, the block gets
  one copy with the mirror flag clear, and the scrub mirrors it later.
- **The pair otherwise counts as one block.** Births, the free map, dead lists, shared blocks and
  discards all treat it that way: both bits are set, both are freed, both are discarded.
- **Reading:** a block that fails its check is read from its partner. The tree it is in is marked
  changed, so the next commit writes both copies afresh.
- **What is not mirrored:** file data and the nodes naming it, which backups are for; the intent
  log, which lasts one commit; and sealed volumes, which are written again rather than repaired.

The second address is computed rather than stored. A stored one needs room in the pointer that the
128-bit check now fills, and 64-byte pointers would halve the fanout and double every tree.

**What it costs.** Commits write a second copy of the table, the maps, the lists, directories and
upper nodes, behind the same two barriers. Copies of contiguous blocks are contiguous too, so they
add no more requests than the originals need. `measure=fsync` and `measure=manyfiles` say how much
time that is.

What other systems keep on one disk:

| System | Metadata copies |
|---|---|
| ZFS | Two of all metadata by default, and three of the pool's own. `redundant_metadata=most` keeps one copy of the lowest indirect blocks, to speed up random writes, and `some` and `none` keep fewer still |
| Btrfs | Two of all metadata (the DUP profile), on solid-state disks too since btrfs-progs 5.15 (2021) |
| ReFS | Checksums all metadata, but repairs only from a mirrored or parity Storage Space; on a bare disk, a damaged block is an error |
| APFS | Checksums its metadata, with no second copy that Apple documents |
| ext4, XFS and NTFS | Copies of the superblock or boot sector, and NTFS's of the start of its file table; their repair tools rebuild the rest from what survives |

So the copy-on-write systems that check everything and mean to repair themselves, ZFS and Btrfs,
duplicate metadata even on one solid-state disk. Those that leave reliability to the device only
detect the damage.

### Repair and scrubbing

- **The scrub** runs in DesktopFs on a mounted volume. It runs one piece at a time when the volume
  is [quiet](storage.md#discarding-free-blocks), as the discard pass does, and only on AC power, or
  when asked. It:
  - reads every block that the checkpoint, the snapshots and the lists reach, and checks it;
  - rewrites damaged mirrored blocks from their copies;
  - mirrors metadata that has one copy;
  - logs every file holding damaged data, with the range;
  - frees blocks that are marked used but reached by nothing and listed nowhere.
- **`fsck VOLUME`** checks a volume that is not mounted, as `mkdesktopfs.py --check` does on the
  host, and `--repair` fixes it. `mkdesktopfs.py --repair` does the same on the host. Beyond what
  the scrub does, repair:
  - rebuilds the free map, dead lists and object map from what is reachable;
  - falls back to an older checkpoint whose whole tree still checks;
  - puts each object that no directory names back in its recorded parent, named by its number, or in
    `Lost files` at the volume's root when the parent is gone too;
  - on request, turns a damaged range of a file into a hole, so the rest of the file reads.
- **Damage nothing could repair** sets a flag in the checkpoint. Every mount then logs it, and
  Settings shows it, until a repair clears it.

Today `--check` reports blocks that nothing reaches, and nothing reclaims them
([storage.md](storage.md#snapshots)).

### Nothing leaks

- **A failed commit.** Today it gives its changes back to the next commit, but the blocks it
  reserved for nodes, table and map stay marked used, and the next commit's map publishes them used
  for good. A commit that failed writing its checkpoint may also have written it. Then the next
  mount chooses it, and that checkpoint names an intent log that was given back. An `fsync` that
  wrote to the old log in the meantime is then lost.

  Under this proposal:
  - A commit that fails before writing its checkpoint gives back everything it took.
  - One that fails writing the checkpoint, or the barrier after it, stops the volume from writing:
    writes, `fsync` and commits fail with `EIO`, reads go on, and the next mount settles which
    checkpoint holds.

  Btrfs and XFS stop writing when a metadata write fails, and ext4 when its journal does, since such
  errors rarely go away.
- **An orphan holding blocks a snapshot may hold.** Today a commit publishes an orphan as a cleared
  slot and frees its blocks in the map, but blocks born no later than the newest snapshot stay
  marked used and on no list ([storage.md](storage.md#removed-open-files)). The kept list now holds
  them. Each commit rewrites it from memory, which is small since it needs a snapshot and an open
  removed file at once. A mount moves the whole list onto the live dead list, since no file is open
  then.
- **Anything else** is reclaimed by the scrub.

### Snapshots

- **Taking and forgetting** work as now ([storage.md](storage.md#snapshots)). The record also says
  how much forgetting would free.
- **Mounting.** A snapshot is mounted read-only on request, as a volume of its own under `/Volumes`
  named `<label> (<snapshot>)`. That mount is a second DesktopFormat on the same Reader, reading the
  snapshot's table and nothing else. The live volume frees nothing the snapshot holds while the
  snapshot exists, and forgetting a mounted snapshot waits until it is unmounted. Its objects have
  the live volume's numbers, and their births tell a file from a later one that reused its number.
- **Reverting** returns the live volume to its newest snapshot. To go further back, the snapshots in
  between are forgotten first, as ZFS's rollback requires. The checkpoint names the snapshot, and
  the next mount reverts before serving anything, so no program sees files change under it; for the
  user volume that means a restart. Reverting:
  - frees the blocks born after the snapshot that the live volume uses, found by a walk that skips
    every node born no later than the snapshot;
  - drops the live dead list, whose blocks the snapshot holds and the live volume now uses again;
  - makes the object map again from the snapshot's table.
- **A `snapshot` command** takes, lists, forgets, mounts, unmounts and reverts, and sends and
  receives. Only the test suite takes snapshots today.
- **Encryption.** Snapshots hold blocks under the key generations they were written in. A generation
  leaves the key area only once nothing holds blocks under it, which is why conversion asks to
  forget snapshots first
  ([encryption-proposal.md](encryption-proposal.md#turning-encryption-on-and-off)).

Automatic snapshots, such as an hourly one kept for a day, are a policy over this. That policy is
for the backup proposal ([Send and receive](#send-and-receive)).

### Safe saves: exchange and drafts

The powerbox gives a program one file, so the program cannot make a temporary file beside it and
rename that over the original. It has to write the file in place, and a crash part way leaves the
file half written ([open.md](open.md#limitations)). Two operations fix that:

- **`File.exchange(other)`** swaps the contents of two files on one volume in one step. Swapped:
  - the tree;
  - the length;
  - the modification time.

  Each file keeps:
  - its number, birth, parent and name;
  - its creation time and mode.

  Both files' **Contents** generations advance, and so does their **Grafted** generation. A commit
  takes both changes or neither, as a rename installs both directories. Directories are refused.
- **`File.draft()`** makes a new, unnamed file on the same volume as a given one. It is an orphan
  from the start, so it disappears when closed, as Linux's `O_TMPFILE` files do.

A program saving a file it was given:

1. Makes a draft.
2. Writes the new contents into it.
3. Syncs it.
4. Exchanges it with the file.

It needs no access to the file's directory. The file keeps its path, so the powerbox grant still
names it. It also keeps its identity and creation time. The draft then holds the old contents and
goes away on close. Linux's `RENAME_EXCHANGE` swaps names, which moves the identity with them. The
exchange here is closer to Windows's `ReplaceFile` and the old macOS `exchangedata`.

Until the intent log records exchanges, the exchange commits. The log kinds that make a safe save as
cheap as an append are:

- making a file;
- removing a name;
- a rename;
- an exchange.

`measure=fsync` already times a rename-over save at 1,623 µs, against 359 µs for an append
([storage.md](storage.md#flush-cost)).

### Clones

Cloning a file makes a new file whose tree names the same data blocks:

- **The clone's nodes are copied**, about one block in 128 of the file. Its data blocks are shared,
  and a write to either file takes a new block, as every write already does.
- **The shared-block table** lists runs of blocks that more than one live file names, with how many
  more. A block in no run has one owner. Freeing a block looks it up first: a block in a run loses a
  reference, and any other block is freed, or goes on a dead list, as now.
- **Snapshots need no counts.** Births still decide whether a snapshot may hold a block, and a block
  reaches a dead list only once the last live file stops using it.
- **Where it is used:**
  - Files copies within a volume by cloning, and `cp` can too, through a call the C library adds.
  - A draft can start as a clone, so an editor saving a large file writes only the blocks it
    changed.
- **Sharing across rewrites.** Encryption conversion keeps shared blocks shared, by rewriting each
  block once and remembering where it went. Send does not: it sends a shared block once for each
  file.

APFS (`clonefile`), Btrfs and XFS (`FICLONE`), ReFS block cloning and OpenZFS 2.2's block reference
table do the same. OpenZFS's table also counts only the blocks that are shared.

### Send and receive

A node is never born earlier than what it names, since a change rewrites every node above it.
Everything born after a generation is therefore found by walking only the nodes born after it, and a
stream from one snapshot to a later one costs in proportion to what changed between them, not to the
volume.

- **What a stream holds**, for each object, in number order:
  - **An object that changed since the older snapshot:** its header, and its blocks born after that
    snapshot.
  - **An object born or grafted since then:** all of it. An exchange or clone gives a file blocks
    older than the snapshot that the file did not hold then.
  - **An object the older snapshot had that is gone, or whose number was reused:** a removal.
  - **Directories:** their changed blocks as they are, since a replica's directories match the
    source byte for byte.

  A full stream is a stream from nothing.
- **A replica** is a volume made by receiving a full stream, and keeps the source's object numbers.
  It is mounted read-only. A stream received into it ends in a snapshot that records the source
  snapshot's UUID. An incremental stream names the source snapshot it starts from, and is refused
  unless the replica's newest snapshot was received from that snapshot. A replica changed since that
  snapshot reverts to it first.
- **Encryption.** Sending reads through the source's key. The replica encrypts under its own key,
  which unlocks with the person's like any other volume's. A stream written to a file is encrypted
  as a whole under a key from the person's key, unless a clear one is asked for.

ZFS (`zfs send -i`) and Btrfs (`btrfs send -p`) work the same way. **Backups** are built on this:

- a backup disk is a replica of `/User`;
- it receives a stream every hour and keeps snapshots, thinned to hourly for a day, daily for a
  month and weekly after that;
- its history is browsed by mounting its snapshots;
- a volume is restored by sending one back.

Backing up to the NAS works the same way, with the replica in an image file on the share, which
needs a block device over a file, as Time Machine keeps a disk image on a network share. Backups
want a proposal of their own.

### Sealed volumes

Does a sealed volume need more than its one checksum? Yes. Today's seal is a SHA-256 of the whole
volume's blocks in use, which the first mount checks by reading and hashing all of them (132 MiB on
today's aarch64 production build). After that:

- **A block changed after mount goes unnoticed.** Whatever changes it, a write to the partition or
  the device itself, changes system code at its next page-in.
- **Page fills check nothing**, not even the xxHash64.
- **Nothing signs the seal**, so whoever can replace the image can replace the digest
  ([storage.md](storage.md#compression-and-sealing)).

Under version 3, a sealed volume's pointers carry SHA-256 truncated to 128 bits, which makes the
volume's own tree a hash tree. The seal becomes a SHA-256 over the superblock, with its seal field
zeroed, and the one checkpoint. So:

- **Mounting** reads and checks two blocks, rather than the whole volume.
- **Every read** is checked against its pointer, up a chain that ends in the seal, for as long as
  the system runs. A block changed at any time fails when it is read, and the file read fails rather
  than returning it.
- **The cost** is SHA-256 over each block read, once per page fill. On the Mac mini's M4, one core
  hashed 4096-byte blocks at 3.2 GB/s (`openssl speed -evp sha256 -bytes 4096 -seconds 2`, OpenSSL
  4.1.0, 2026-11-23). The laptop's processor has the SHA instructions, but is unmeasured.
- **Signing the seal later** needs no further change. It is one value that a verified boot chain can
  sign, as Apple signs the seal of macOS's system volume. A separate verity tree, as dm-verity
  keeps, would repeat the tree the volume already has.

A sealed volume's pointers need 128 bits of the hash. An attacker who did not build the image has to
find a second block matching a given hash, which takes about 2^128 work. One who builds the image
could look for collisions in 2^64, but could then put anything in it.

### Compression

A **chunk** is 16 blocks of a file, 64 KiB, aligned within the file. That is one page fault's read
today ([storage.md](storage.md#compression-and-sealing)).

- **Layout.** A compressed chunk is stored in `n` blocks, fewer than 16, named by the chunk's first
  `n` pointers. The rest of the chunk's pointers are empty.
  - The first pointer's flags give the algorithm and `n`.
  - The stored bytes are a 4-byte length, then the compressed data.
  - Every block keeps its own pointer and check, so births, dead lists, mirrors, shared blocks,
    discards and encryption treat compressed blocks like any other.
- **When a chunk is compressed.** Only when it saves at least one block. A chunk that would not is
  stored raw and needs no decompressing.
- **What it replaces.** It replaces the compressed stream, with its `stored` length, chunk table and
  read-only files. The stream's writer decides by rounding down, so 1,423 of the 1,925 files on
  today's aarch64 production system volume are compressed without saving a block. Each of their
  reads then decompresses for nothing.

Measured on `build/aarch64/production-Desktop.img`, built 2026-11-23, holding 205.6 MiB of file
data:

| How the files are stored | Space |
|---|---:|
| Today: an LZ4 stream per file | 128.9 MiB |
| LZ4, per chunk | 134.9 MiB |
| zstd level 3, per chunk | 111.4 MiB |
| zstd level 19, per chunk | 100.5 MiB |

Rounding each chunk up to whole blocks costs LZ4 4.7%. zstd more than makes that up, at a cost when
decompressing. Throughput for the same data in independent 64 KiB blocks, on one core of the M4,
2026-11-23 (`lz4 -b1 -B4` from lz4 and `zstd -b3 -B65536` and `-b19` from zstd, both Homebrew):

| Algorithm | Compressing | Decompressing |
|---|---:|---:|
| LZ4 | 1.0 GB/s | 5.0 GB/s |
| zstd level 3 | 0.54 GB/s | 1.45 GB/s |
| zstd level 19 | 9 MB/s | 1.05 GB/s |

- **The system volume** uses LZ4. zstd takes 14 to 22% less space, but decompresses at a third to
  a fifth of LZ4's rate. The algorithm field leaves room for another, which nothing writes.
- **Writable volumes** compress nothing until [measurements](#compressing-writable-files) show it is
  faster.
- **Writes from the host.** `mkdesktopfs.py --update` can compress what it adds as it compresses a
  sealed volume, since compressed files are now writable. That covers bundles that `ports.py
  install` puts on a data volume.

Other systems:

- **ZFS** compresses each record with LZ4 by default.
- **Btrfs** compresses extents of up to 128 KiB with zstd, LZO or zlib.
- **Windows** compresses read-mostly files in the background with CompactOS, outside NTFS's own
  compression.
- **APFS** compresses files only when a tool writes them so, not on the ordinary write path.

### Compressing writable files

On a writable volume, compression is worth having only if it makes reads and writes faster by moving
fewer bytes; the space it saves is not the point. That is not established for the laptop, and what
is known points the other way for now:

- **What the laptop waits for.** In `sample -t 10 -c sample,sched,pager` captures of a cold Chromium
  launch on the HP laptop (x86_64 production, 2026-11-22), the time from a page fault to its pages
  went mostly to DesktopFs's one thread, not to the SSD. DesktopFs was running for 55 to 78% of the
  critical path and the device for 11 to 26%, and that thread's cost per block put its ceiling near
  300 MB/s.
- **What compression saves.** Fewer bytes come from the device and pass through the NVMe driver's
  copy into its bounce buffers, which was about a third of that driver's processor time. Fewer
  blocks are written, which spares the SSD, and fewer are freed and discarded, and discards stall
  this SSD's reads.
- **What it costs.** DesktopFs decompresses each chunk, on the thread that is already the limit.
  Today a fill gives the file the very pages the device read into; with decompression, it writes
  new pages instead. LZ4 decompresses at 5.0 GB/s on one core of the M4, and the laptop's cores are
  slower and unmeasured. Writeback compresses at about 1.0 GB/s on that core, and `fsync` waits
  for it.
- **What it does not change.** The number of requests follows a file's runs, not its bytes.
- **What encryption and sealing change.** Both work on the bytes stored, so compression gives them
  less to do. On one core of the M4, a 64 KiB chunk stored in two thirds of the space saves about
  1.6 µs of AES-256-XTS against 13 µs of LZ4 decompression. On a sealed volume it saves about 7 µs
  of SHA-256, since hashing is slower than the cipher. The laptop's AES, without VAES, is unmeasured
  and would make the cipher's share larger.
- **How the system volume differs.** It is compressed once, on the build machine. A writable volume
  compresses in writeback and writes whole chunks again when part of one changes. It also holds
  much that is compressed already, such as media, a browser's cache and Git's packs, which
  writeback would try to compress and then store raw.

So on the laptop as it is, compression would most likely move work from the device, which sits
idle much of the time, to DesktopFs, which is the bottleneck. It would win on a slow device, such as
a USB stick, a SATA disk or a volume in an image file on the NAS. It could win on the laptop once
DesktopFs's data path runs on several threads and the SSD becomes the limit.

Phase 9 therefore starts by measuring on the laptop:

1. `measure=reads`, which is new: reading a compressible file in order and at random, raw and
   compressed, on an encrypted volume as the laptop's will be, timing each and DesktopFs's processor
   time.
2. A cold Chromium launch with its bundle stored raw and stored compressed. From phase 2, the host
   writer can store either.
3. `measure=writes` with compression on and off.

Compression on writes is built only if these show a gain, and only for the volumes and files that
gain. The same measurements say whether LZ4 speeds up the system volume on NVMe. It is compressed
today, but has never been compared with an uncompressed one on the laptop.

### Delayed allocation

This needs no format change, but compression of writable files depends on it, and it removes the
part of desktopfs that has had the most bugs.

Today `File.allocate` takes a block for each page it grants, and writeback writes into that block,
possibly several times, in place. Hence:

- **unwritten blocks**, whose reads go to the block they replaced;
- **unsettled blocks**, which a commit must not publish;
- **the settled report** from the library;
- **the bugs that followed**, such as blocks written in place after they settled
  ([storage.md](storage.md#transactions-and-free-space)).

With delayed allocation:

- **`allocate` reserves** a block for each page it grants, as a count. A full volume is still
  `ENOSPC` at `write()`, never at writeback.
- **Writeback takes the blocks** when it writes, knowing how long the run is, which places data
  better than block-at-a-time grants.
- **No block is written twice.** Each writeback goes to new blocks, and a commit publishes the last
  writeback that completed. Unwritten and unsettled blocks are gone.
- **Freeing is as now.** A block that no commit published is freed at once; any other is freed
  through `give`, as now.

ext4, XFS, Btrfs and ZFS all allocate this way.

### Encryption

The format parts of [volume encryption](encryption-proposal.md) are all in the first phase here:

- the key area in both root areas;
- each pointer's key generation;
- the checkpoint's clear part and its record of conversion progress.

So encryption's own phases add code but no format change, and a volume formatted under version 3 can
be encrypted later without another reformat. The 128-bit check is where the [later
authentication](encryption-proposal.md#later) puts its MAC, so that needs no new version either. A
mirror is a copy of its block's ciphertext, encrypted under the original's block number, so it
checks against the same MAC.

## Cleanups

Besides what each feature replaces, version 3 drops:

- the legacy mode flags and the mode-present flag;
- the checkpoint field that names the intent log, added without a version change, which becomes an
  ordinary field;
- the compressed stream, its `stored` length and its chunk table, and with them the rounding that
  compresses files saving no block;
- the read of the whole object table at mount;
- the read of the whole sealed volume at mount;
- fills that check nothing;
- `File.version` read from a root pointer's birth;
- seconds as the unit of time;
- the eight pointer bytes written as zero.

Left as they are, since they are not format matters:

- memory that grows with every file a volume has seen ([storage.md](storage.md#many-files));
- fills that take no file lock;
- one DesktopFs process serving removable volumes alongside the user volume
  ([encryption-proposal.md](encryption-proposal.md#other-volumes)).

## Performance

The new layout costs the following, to be measured against version 2 on freshly made volumes:

| Change | Cost | Measured by |
|---|---|---|
| Mirrored metadata | Twice the metadata blocks per commit, with the same barriers | `measure=fsync`, `measure=manyfiles` |
| 128-byte headers | Table blocks hold half as many objects; mount reads the object map instead | `measure=manyfiles`, mount time with many files |
| XXH3-128 and checked fills | One hash over each block read; XXH3 is the faster xxHash, but unmeasured here | `measure=crypto`, which the encryption proposal adds, extended to the hashes |
| Copies of checkpoints | One more 4 KiB write per commit, before the same barrier | `measure=fsync` |
| Checked sealed reads | SHA-256 over each block a fill reads, against today's one pass over the whole volume at mount | Time to `/Desktop` mounted and to the shell, at boot |
| Compression per chunk | 4.7% more space than today's LZ4 stream | `Desktop.img`'s size |

Everything else, such as clones, exchange, snapshot mounts and streams, costs only when used.

## Phases

Each can be tested and committed by itself:

1. **The new layout** in both writers: `desktopfs.h`/`.cpp`, `tools/desktopfs.py`,
   `tools/mkdesktopfs.py`, and `EmptyVolume` with its byte-for-byte test. It includes:
   - pointers, headers with every field kept current, and the checkpoint;
   - the object map and the kept list, with the shared-block table and the new snapshot fields empty
     until their phases;
   - roots at both ends, and feature bits;
   - the intent log's kind;
   - XXH3-128 checks, and every fill checked;
   - the [failed-commit](#nothing-leaks) handling.

   The suite runs as it does. New tests:
   - the host writes a volume with block 0 and slot 1 spoiled, and the guest mounts it from the
     end's copies;
   - the suite spoils `Format.disk`'s volume through `VolumeRegistry.claim` and checks that a read
     fails rather than returning the block.
2. **Sealed volumes and compression:**
   - SHA-256 checks and the new seal;
   - chunks in both writers, with LZ4 in the reader, and the stream removed.

   This is the last phase that changes the layout. The laptop's user volume is formatted again after
   it ([The reformat](#the-reformat)).
3. **Mirrored metadata, the scrub and `fsck`.** Tests: a mirrored block spoiled on `Format.disk`
   reads from its copy and is rewritten; `fsck --repair` puts back an object whose directory block
   was spoiled.
4. **Delayed allocation**, which removes unwritten and unsettled blocks. The suite's write tests,
   `measure=writes` and `measure=fsync` before and after.
5. **Snapshots:** names, mounting, reverting, held counts and the `snapshot` command.
6. **Exchange and drafts:** `File.exchange`, `File.draft`, the C library's calls, saving in the
   Editor, and intent log kinds for making, removing, renaming and exchanging, with
   `measure=fsync`'s rename-over save.
7. **Clones:** the shared-block table, cloning in Files and `cp`, and a test that removing either
   file keeps the other's contents and frees the blocks once both are gone.
8. **Send and receive:** streams, replicas, and `snapshot send` and `receive`. The suite sends a
   volume to `Format.disk`, changes it, sends the difference, and compares.
9. **Compression of writable files**, built only if the [measurements made
   first](#compressing-writable-files) show it is faster on the laptop.

Volume encryption follows phase 2 and needs nothing from the phases after it.

## The reformat

- **Build images** are made again by the build, as for any format change.
- **Sticks** are written again with `tools/deploy.py`.
- **The laptop's user volume** is copied off, formatted, and copied back.

A build of phase 1 or later refuses a version 2 volume. The laptop takes no such build until
encryption's first three phases are in. Its user volume is then formatted once, encrypted from the
start, so it never holds anything in the clear
([encryption-proposal.md](encryption-proposal.md#turning-encryption-on-and-off)). Until then it
stays on the last version 2 build, whatever is published to the NAS.

## Considered and set aside

- **Several file systems in one volume**, as ZFS datasets, APFS volumes and Btrfs subvolumes are.
  These would let one backup disk hold replicas of several volumes, and snapshots be cloned
  writable. The cost is dead lists and space accounting per tree. One replica per volume, in a
  partition or an image file, serves a person with one user volume.
- **Writable snapshots.** Dead lists assume one line of snapshots, each newer than the last.
- **64-byte pointers**, for a stored mirror address and spare room. They halve the fanout and double
  every tree's nodes.
- **A separate verity tree** for sealed volumes, which would repeat the volume's own tree.
- **Converting version 2 volumes.** Only the laptop's user volume and test images would use it, and
  the host tool reads a whole image into memory, which a laptop partition is too large for. Copying
  the files off and back is simpler.
- **Sending encrypted blocks as they are**, as ZFS's raw send does. XTS's tweak is the block number,
  so a block cannot move without being encrypted again. Encrypting the stream gives an untrusted
  destination the same protection.
- **Deduplication.** It needs a table of every block's hash, in memory to be fast. Clones cover
  copies, which are the common case.
- **A name index on disk, hard links, extended attributes and access times.** None is planned. An
  attribute table can join the checkpoint's structures later without a new version. Hard links would
  end the one-parent rule that **Parent** relies on.
- **Another block or chunk size.** Both equal what the page cache and a fault move.
