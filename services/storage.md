# What a volume is here

A volume is a tree of blocks that is never written twice. Changing a file writes new blocks for the
bytes, new blocks for every node that pointed at them, and a new root. The blocks it replaced are
still there, holding what they held, until nothing refers to them. Committing all of it is one block
reaching the disk, and crashing before that block reaches the disk is the previous root still being
the root.

That is the whole of the model. Everything below is what the blocks are, what the one rule is that
keeps the space accounting honest, and why a snapshot is a root that was kept rather than a feature.

## The shape

```
  block 0        superblock         magic, geometry, label, uuid       written once, at mkfs
  blocks 1-4     checkpoint slots   generation, checksum, the object table's own header
                                    slot g mod 4 holds generation g
                       │
                       ▼
             ┌── the object table ──┐   an object whose bytes are 64-byte object headers
             │                      │
        object 1                object 2, 3, ...
      free space map          root directory, files, symlinks
             │                      │
             └──── pointer tree ────┘   256 pointers to a node; a pointer is {block, checksum}
                       │
                       ▼
                  data blocks
```

Above this sits nothing new. `library/filesystem` still owns the pager loop and the page cache, and
`services/vfs` still owns the namespace; this document is about what `Format::extent` reads from and
what `Format::allocate` writes to. See `services/files.md` for everything above the extent.

## Why copy-on-write

Because a container is a subtree that starts from a snapshot and diverges from it, and there is no
way to build that on a format that overwrites. Not on FAT, whose cluster chains are edited in place,
and not on ext2 or ext4 either: a snapshot of an overwriting format has to copy what is about to be
overwritten *before* the write, which is a journal, a second copy, and a decision at every write
about whether one is needed. A format that never overwrites has already done it.

Three more things fall out of the same property and none of them cost anything extra.

**Crash consistency, without a journal.** Nothing a checkpoint points at is ever modified while that
checkpoint is the newest one, so there is no window in which the volume on the disk is a state the
format cannot read. A journal exists to reconstruct such a window. There is none here, and so there
is no `fsck` either: a volume is either the newest checkpoint or the one before it.

**Integrity, without a second structure.** A pointer carries the checksum of what it points at, so
the tree is a Merkle tree and the root checksum covers every byte transitively. That is what the
read-only system install wants and it is the same field that catches an ordinary bad sector.

**Snapshots, without reference counts on the fast path.** A snapshot is a root that was kept. Taking
one costs writing a name and 64 bytes. What it costs instead is on the reclaim side, and that is
discussed where it belongs, below.

## Blocks, pointers, objects

**A block is 4096 bytes**, equal to a page, because the cache is page-granular and a block that did
not match would make every fill straddle. The device underneath is 512, so the format multiplies
when it answers `extent()` and the library never learns there were two units.

**A pointer is sixteen bytes** -- the block it names and the xxHash64 of the 4096 bytes there -- and
a block that holds nothing but pointers holds exactly 256 of them. There is no header on such a
block, which is deliberate: a header would make the fanout 255 and turn every index in a tree walk
from a shift into a division, and it would be claiming to identify a block that its parent's checksum
already identifies. A pointer whose block is zero is a hole.

**Everything is an object**, and an object is a 64-byte header plus a tree of those pointers:

```
    uint16 type       none, file, directory, symlink
    uint16 flags      executable, readOnly
    uint32 levels     pointer-node levels between the root pointer and the data
    uint64 size       bytes
    uint64 modified   seconds since the epoch
    uint64 created
    Pointer root      the tree, or the one data block when levels is zero
    uint64 reserved
```

`levels` is what makes the tree a radix tree rather than a B-tree, and that is the most consequential
choice in this document. A B-tree over extents is what btrfs and ext4 use and it is where their bugs
live: splitting, merging and rebalancing are three code paths that have to be right under
copy-on-write and under concurrent readers. A radix tree has none of them. It costs a pointer per
block rather than a pointer per run, which is 16 bytes per 4096 -- the same 0.4% ZFS pays -- and in
exchange the walk is arithmetic and the writer is a bottom-up rebuild of a path.

| `levels` | reachable |
|---|---|
| 0 | 4 KiB, the root pointer naming a data block |
| 1 | 1 MiB |
| 2 | 256 MiB |
| 3 | 64 GiB |
| 4 | 16 TiB |

**Reading is what `extent` answers.** A walk descends `levels` nodes to the leaf holding the
requested offset, then runs forward over the leaf's pointers while they name consecutive blocks. A
file the writer laid out contiguously answers a whole leaf's worth -- a megabyte -- from one node
read, which is the case the read-only system install is entirely made of.

## Holes

A copy-on-write format has holes whether or not it means to. `Format::allocate` is asked about the
range being written and nothing else, so a file grown by `setSize` and then written near its end has
blocks at the end and nothing in the middle.

The library's fill loop used to break on an extent of zero length, which is right for the end of a
file and wrong for a hole: the bytes after it would have arrived as zeroes however real they were.
FAT has no holes, so nothing had noticed.

So the contract gained one case and lost none: **an extent whose block is zero is a hole of that
length**, the fill skips it -- the scratch buffer is already zeroed for exactly this reason -- and
carries on. Zero length still means the end of the file. FAT never returns block zero, so nothing
that existed before changed.

## The object table, and where the recursion stops

Object headers are the bytes of an object of their own, so object *n*'s header is at offset *n* × 64
of it, and the table grows the way any file does. Which raises the obvious question of where the
table's own header lives, and the answer is that it does not live in the table: **the checkpoint
holds it inline.** That is the one place the recursion has to stop and it stops in the one block that
is written last anyway.

Object 0 is never allocated, because `DirectoryEntry.inode` has to be nonzero -- the schema says so
at length, and zero inodes are what made zsh believe it was in `$HOME` wherever it was. Object 1 is
the free-space map and object 2 is the root directory, so `Format::root()` is the constant 2.

## Directories

A directory's bytes are packed records, none straddling a block:

```
    uint64 object      zero for a record that was removed
    uint32 recordLength   eight-byte aligned
    uint16 nameLength
    uint8  type
    uint8  flags       executable
    char   name[nameLength]
```

A record of zero length ends the block, and a record whose object is zero is a hole the scan carries
on past. Lookup is a scan, which is what the format wants to be for now because `library/filesystem`
already caches a decoded listing per directory and the thing that would justify a hash index is a
directory nobody has yet.

Everything above the format asks a directory one question -- what does it hold -- and `records` is
where that is answered. It reads every block, decodes, and drops two kinds of record: one whose
object is zero, and one naming an object the table does not hold. The second is a record that
outlived what it named, and dropping it is what keeps a name from becoming one that can be neither
looked up nor created: `list` and `create` both read through `records`, so they cannot disagree
about whether a name is taken, and the next change to the directory packs the record away.

A change rewrites the whole directory rather than editing it, which is what copy-on-write would do
to the blocks anyway, so a removal reclaims the space its record occupied.

Removing a name clears the object's header, which is what the table then carries for it, and the
order matters: the directory is written first, because it is the last step that can fail. A cleared
object whose name still reached it is the state the paragraph above has to tolerate, and this is
what stops it being made.

## Free space, and the one rule

Object 1's bytes are a bitmap, one bit per block, 128 MiB of volume to a block of map. The allocator
keeps a cursor and hands out the next free run from it, which is what makes files contiguous and
therefore what makes `extent` cheap.

The map is an object, so writing it allocates blocks, so the map changes -- which is a loop, and the
way out of it is that the map's *size* is fixed by the volume's rather than by what is on it. How
many blocks a commit needs for the map is therefore known before anything is allocated: a commit
works out every dirty node it will write, allocates for those and for the map's own blocks in one
pass, and only then serialises. Nothing has to be repeated.

The host writer runs its layout twice, and it is the mirror of this rather than a contradiction:
there the map's size is likewise fixed, and it is the *contents* that are not known until the layout
has settled. Two passes over an unchanging set of block numbers is a fixed point reached in one
step, and `tools/mkdesktopfs.py` asserts that it was.

And then the one rule, which is the thing in this design most easily got wrong:

> **A block freed by the current transaction may not be allocated by the current transaction.**

The previous checkpoint still points at it. If this transaction hands it to something else, writes
it, and then tears, the mount falls back to that checkpoint and reads its own old data out of a block
that now holds somebody else's. So freeing marks the map -- a later mount of *this* checkpoint will
see it free, correctly, because this checkpoint does not reference it -- but the in-memory allocator
holds the block back until the commit has completed. One transaction of deferral, and no more than
one, because once a checkpoint is durable the one before it is never chosen again.

## The transaction

It maps onto flush points that already exist, and nothing new decides when to write.

`Format::allocate` runs at the first write fault, which is where `services/files.md` put it and for
the reason it gives: finding out there was nowhere to put the bytes after they have been written is
the failure this avoids. It allocates new blocks, updates tree state **in memory only**, and returns.
`extent` answers with the new blocks from that moment, which is safe because the kernel does not
reclaim a dirty page -- the bytes cannot be asked for from a block they have not reached yet.

**And it copies the old block into the new one**, which looks redundant and is not. A page granted
here may never come back dirty -- reclaimed, or written and collected by an earlier flush -- and the
new block would then be zeroes standing where the file's contents used to be. That copy is what the
words "copy on write" are about, and leaving it out is the one way to lose a file here without
anything having failed.

One more thing the write path has to do that reading never reveals: **shrinking a file empties the
slack in its last block.** What is past the new length is what the file used to say, and the fill
path only zeroes past the length it is told about now -- so a block that kept it would hand it
straight back the next time the file grew.

Then, at `File.flush`, the five-second timer, or unmount:

1. The library writes the pages the kernel collected, to the blocks `allocate` chose.
2. The format allocates for and writes every dirty tree node, leaves first.
3. The free map, per the loop above.
4. **A flush of the device.**
5. The checkpoint slot for the new generation.
6. **A flush of the device.**

Steps 4 and 6 are not optional and step 4 is the one that matters: a checkpoint that reached the
platter before the tree it points at is a checkpoint pointing at garbage, and that is precisely the
reordering a write-back cache is entitled to do.

`drivers/block.capnp` had no flush -- `info`, `read` and `write` and nothing else -- and without one
everything this document claims about crashing would be a claim rather than a property. `Block.flush`
and `VIRTIO_BLK_T_FLUSH` beneath it were therefore the first work rather than a refinement, and
`fsync` returning before anything had reached the medium was a bug they fixed on the way past.

## Mounting

Read blocks 1 through 4, take the highest generation whose checksum validates, and that is the
volume. A torn slot fails its checksum and the generation before it is used. A slot is one block and
generations round-robin through four of them, so a checkpoint can never damage the one it replaces --
which is the entire reason the slots are not fields of the superblock. Block 0 is written at mkfs and
never again.

`probe` is this, and per `services/files.md` probing is mounting: what it read is what the mount
answers out of.

`identifier()` is the superblock's UUID, which is a better answer than FAT's volume serial and is
what `Boot.json`'s `systemVolume` becomes. `label()` is the superblock's label.

## Reads that have already been made

`Reader` in `library/filesystem` keeps the last thirty-two small reads of a volume, and it is not an
optimisation so much as a missing piece. Every operation here walks from a root -- down the object
table to find the object, then down that object's tree to find the block -- so the nodes near the
top are read once per path component of every call. Measured on a test run before the cache existed:
**180,817 reads of 2,104 distinct blocks**, one round trip to the block driver and one transfer from
the device apiece. The most-read block was fetched 4,395 times.

Thirty-two entries take 98% of that, and four thousand take 98.8%. The number is small because the
repeats are concentrated at the top of a tree rather than spread over the volume, which is also why
growing the cache is not what would make it hit more. The run's transfers fell from 182,655 to
4,964, and the suite from 103 seconds to 17.

It lives under `Reader::read` rather than in either format, so `fat` gets it too -- it re-reads its
allocation table the way `desktopfs` re-reads its object table. `readInto` deliberately does not go
through it: that path fills a page of the file cache, which is bytes read once and held by the pager
afterwards, so it has nothing to gain and would evict what does.

Correctness rests on one rule, and copy-on-write is what makes it a cheap one: **a write drops every
entry it overlaps, before the write is sent.** Nothing here overwrites a live block, so this mostly
fires on a block that was freed and handed out again -- the one case that would otherwise serve the
previous owner's bytes. A read already in flight when a write happens is not cached at all, because
what the device answered it with and what the volume now holds are not decidably the same thing.

The assumption underneath is that a volume is written through one `Reader`. That holds because a
volume is a partition and a mount is the only thing that opens one; a second writer to the same
blocks would need to invalidate this cache and has no way to.

## The home volume

`Boot.json` names a third identity beside those two, `homeVolume`, and it is where everything a
program writes on its own behalf goes: `/Home` is a link the namespace serves to a `Home` directory
on that volume, and `$HOME` is `/Home`. Without it a shell has nowhere to keep a history and no
startup file it can edit, because the only other thing mounted is the install and the install is
sealed.

Named by identity rather than found, for the reason the other two are: a label is a display name
and enumeration order belongs to the machine, so on a system with two writable disks neither says
which one is *this machine's* home. A configuration that names none simply has no `/Home`, and the
namespace says so and carries on.

A link and not a mount. The volume is already under `/Volumes` beneath its own label, and mounting
it a second time somewhere else would be one volume wearing two names with nothing saying they were
the same place -- so the second name says outright where it went. Following one costs nothing: the
walker in `library/base-cpp/vfs.cpp` already does it for the toybox commands.

## Removable volumes

The partition and namespace layers are live. `Volumes` watches the Device Registry's complete
generation snapshots for the `block` class, inspects each new disk, and withdraws every partition of
a disk that disappears. `VolumeRegistry.watch(generation)` exposes the same snapshot model to VFS.
Neither `block/N` nor `volume/N` is reused during a boot, even after removal.

VFS probes each newly published partition and mounts every recognized file system beneath
`/Volumes`. Mount names remain unique when labels repeat, and mount device and namespace inode
numbers are monotonic rather than derived from mutable vector positions. If the configured home
identity was absent at startup, its later arrival establishes `/Home` after the `Home` directory is
validated.

Ordinary surprise removal is forced rather than clean. VFS first takes the mount out of the
namespace, then calls `FileSystem.unmount(source)`. The file system marks the mount offline, cancels
timers and outstanding I/O, discards dirty state, detaches pager-backed pages, and makes existing
operations fail with `kCanceled`. Mappings of removed files fault after their resident pages are
revoked; cached data is not written back to a device that is no longer present.

The configured system and home sources are essential. Their removal is unsupported: VFS logs the
loss and terminates the namespace instead of attempting orderly unmount or recovery. No guarantee is
made about continued operation after that point.

## Snapshots

A snapshot is an object-table header that was kept, plus a name. The snapshot table is an object
holding `{name, generation, time, ObjectHeader}` records, named by the checkpoint; taking one is
sixty-four bytes and a name, and it is instant because there is nothing to copy. Opening one mounts
the object table it names, read-only, and the whole tree below is whatever it was.

The cost is entirely on reclaim, and it is larger than it first looks. A block is free when no live
root references it, and the live roots are now the newest checkpoint and every snapshot -- so the
incremental accounting the free map does per transaction is no longer exact, because a block this
transaction stopped referencing may still be somebody's snapshot.

**So while a snapshot is held, nothing is given back at all.** Not only the snapshot's own blocks:
everything a write replaces stays marked too, because telling the two apart one block at a time is
the thing that cannot be done without either reference counts or a walk. A volume being written to
with a root held therefore grows, and what it grows by is what the next sweep reclaims.

That would be a volume that fills up, so **a sweep is what happens before "full" is an answer.** An
allocation that finds nothing free while a snapshot is held sweeps and asks again, and only then
says there is no room -- which is the difference between a volume that is full and one that has not
looked.

**What it costs while it is held is more writes, not just more blocks**, and the size of that is
worth knowing before keeping a root on a volume something is working on. The test suite leaves a
snapshot behind on the data volume every run, so that volume is in this state permanently; running
the suite against it and against a freshly built copy of the same volume:

|  | virgin volume | after ~25 runs |
|---|---|---|
| Block reads | 4,502 | 5,044 |
| Block writes | **331** | **905** |
| Blocks in use | 11 | 145 |
| Run time | 15.1 s | 17.2 s |

Nothing is being recycled, so a block that could have been modified in place is allocated, read and
written instead: the writes are 2.7 times what the same work costs on a volume with no root held,
and the run is 13% longer. Both figures are reversible -- rebuilding the image restores them, and
ageing it again gives them back -- so this is the snapshot's cost and not wear on the image.

Two things follow. A benchmark taken against a volume that has been booted a few dozen times is
measuring this rather than whatever it meant to measure, so reset the image first. And a volume's
used-block count did not settle over twenty-five runs of taking and forgetting a snapshot each time,
which is about four blocks a run that the sweeps are not getting back; whether that is a steady state
arriving slowly or a leak has not been established.

Two ways to know. Reference counts per extent, which is btrfs's answer and is the part of btrfs that
has been hardest to make correct. Or **mark and sweep over the live roots**, which is what this does:
walk every retained root marking blocks, and free what nothing marked. It is O(the volume), and on a
single-user machine with a handful of snapshots that is a trade worth making by a wide margin.

A sweep reads a great deal and so yields a great deal, and a block handed out in one of those gaps
is not among what it marked. So what it settles on is what the roots reach, **plus** what was taken
while it ran, plus what this transaction has stopped using and may not hand out again until it
commits. Getting that wrong is a block given away twice.

**What a checker can and cannot say changes with a snapshot.** A block nothing reaches that the map
calls free is still corruption -- something will be handed it and will write over what is being
read. A block marked in use that nothing reaches is only waste, and while a root is being kept it is
expected. `tools/mkdesktopfs.py --check` says which it found and fails on only the first.

## Compression

A compressed file has neither the same bytes as what is on the disk nor the same number of them, so
there is nothing a location could mean and `Format::extent` has nothing to say. That is why this
needs the second entry point `services/files.md` anticipated: **`Format::fetch` produces bytes
rather than locating them**, and the fill path asks it instead when a listing says the file is
compressed. It is the one thing a format does that is not saying where something is.

The unit is a **chunk** of sixteen blocks, which is a read buffer and also what a page fault asks the
pager for -- so the run the cache wants and the run the format produces are the same run. A
compressed object's tree covers the *stream* rather than the file, which is why its header carries
two lengths; the stream is a table of chunk lengths followed by the chunks, back to back.

LZ4's block format, because the decompressor is fifty lines and the format is small enough to be
sure of. The compressor is `tools/lz4.py` and the decompressor is in
`services/desktopfs/desktopfs.cpp`, and **nothing about a volume can catch them disagreeing**: a
chunk that expands wrongly is a file that reads wrongly, with every checksum and the seal intact.
What catches it is the running system reading a compressed install byte for byte, which is why that
test matters more here than anywhere else.

A chunk that grew is stored as it was, and a file that grew is not compressed at all -- storing one
anyway would cost a decompression per read to save nothing.

**It pays for itself.** The install falls from 2216 blocks to 1260, and the boot gets *faster*:
6.6 seconds against 7.0 sealed and uncompressed, because there is less to read and less to hash than
there is work in expanding it. That is only true because the stream is read in runs; reading it a
block at a time cost a round trip per four kilobytes and made the same boot 8.2 seconds.

**Only on a volume nothing writes.** Nothing here compresses on the way in -- `allocate` and the
rest know nothing about it -- so a compressed file can only be one the host writer made. In practice
that means a sealed volume, which refuses writes anyway.

## The seal

xxHash64 in a pointer catches a bad sector and a misdirected write, which is what it is for. It is
not collision resistant and was never meant to be, so it does not survive somebody who is trying --
and it says nothing at all about a block no pointer names, of which a volume has plenty: the
checkpoint slots that have not come round yet, and anything the free map is holding.

So a volume can carry a **seal**: a SHA-256 over every block it is using, in order, recorded in the
superblock when it is built. The superblock is covered too, taken with its own checksum and the seal
itself read as zeroes -- so neither has to be settled before the digest is computed, which is what
makes sealing possible in one pass at all.

**A sealed volume may not be written to**, and that is a property of the format rather than a policy
above it. A digest of a volume that then changed would be a digest of nothing, so the only way for
the answer to stay true is for there to be no second answer; `Format::readOnly` is how the format
says so, and it is asked after the probe because it is something read off the volume. `/Desktop` is
therefore read-only twice over: because the namespace mounts it that way, and because the volume
itself refuses.

It is verified at mount and not on demand, because a seal nothing checks is decoration. That costs
reading the whole install and hashing it -- measured at about 0.8 seconds for a nine megabyte
install on the emulated PC, against a six second boot. Worth knowing before the install gets much
larger; what would fix it is reading ahead of the hashing rather than in step with it, since the two
are serialised now and need not be.

**What this is not is a signature.** A signature needs a key the machine already trusts before it
runs anything, and there is nowhere here to keep one: the boot partition is as writable as whoever
holds the disk, and nothing verifies the kernel or the archive that reads it. Sealing answers "is
this the install that was built?" and answers it well. Answering "and was it built by someone I
trust?" starts at the firmware and is a different piece of work entirely.

## What the format records about a file

An executable bit and a symlink, and neither ownership nor permission bits.

Not an oversight and not laziness: this is a single-user capability system. Isolation is a process
being handed a different root -- `Vfs` serves one method and a `Directory` handle *is* the authority,
which is the reasoning `services/vfs/vfs.cpp` gives for having no `resolve(path)` at all. A mode bit
saying whether a different user may read a file describes a question this system does not ask, and
`getuid()` already answers zero.

The two that earn their place both have something that acts on them today. The Loader has a use for
knowing what is executable. And symlinks are what `ports/toybox` is installed with: one multicall
binary in `/Desktop/Apps`, and a link beside it per command, which is how upstream expects a
multicall binary to be reached and what a shell finding a name on `PATH` needs to find.

A symlink's target is the contents of its one data block and its length is `size`. Nothing is stored
inline in an object header, which costs a symlink a whole block and buys one code path.

## The disks

Three of them, each a disk with a master boot record and one partition, and a drive of its own
wherever they are attached.

| Image | Partition | Contents |
|---|---|---|
| `Boot.disk` | FAT32 | What firmware reads before anything of ours runs. GRUB and its `grub.cfg` on the PC; `config.txt`, `kernel8.img` and the boot archive on the Pi. |
| `Volume.img` | desktopfs | `/Desktop` -- the install. Mounted read-only. |
| `Data.img` | desktopfs | `/Volumes/Data` -- writable, and the home volume. |

**Three files rather than one**, because one file holding all three would be a second copy of every
partition on the host and buys nothing here: QEMU is as happy with three drives as with one, and the
partition layer cuts a volume out of a disk the same way either way. What it costs is that there is
no single artefact to write to a USB stick or an SD card. Assembling one is a step that belongs
where that medium is made -- it has to know the target's size and would be laying out a partition
table over these three payloads -- and it is not written yet.

Each image keeps a table with one entry in it rather than being a bare volume. That is not
ceremony: block zero of a volume is not block zero of the disk it sits on, and that difference is
the whole of what `services/volumes/volumes.cpp` does. A disk with no signature is not an error and
is not a volume either -- `Disk.img`, the block driver's raw-sector fixture, is exactly that.

GRUB goes in `Boot.disk`'s boot sector and the gap behind it, and reads its configuration off the
partition -- which is what a PC booting this off a USB stick does, so there is no separate ISO and
no second boot medium to keep in step. The virt board has no firmware that reads a disk, so QEMU is
handed the kernel and the archive directly there; the partition still carries them, under the names
a Pi's firmware wants, for the machine that does read them.

MBR rather than GPT because `services/volumes/volumes.cpp` gives GPT's only justification as UEFI,
which this does not add, and because the Pi's firmware has always been happiest with one. The 2 TiB
ceiling that comes with it is noted rather than regretted.

The boot partition is FAT and stays FAT, and `FatFs` stays with it. There is no arranging this away:
the Pi's boot ROM reads FAT and nothing else, and a UEFI machine's system partition is FAT by
specification. The boot archive stays too, and for the reason it always existed -- the Loader,
`Volumes`, a block driver and a file system have to be running before a volume can be mounted, and
they have to come from somewhere that is not a volume.

**And the boot volume is read only too.** It holds the kernel that is running and the archive this
machine started from, which is the argument `/Desktop` is mounted read only for, one step earlier.
The boot configuration names it the way it names the system volume: what a mount may do is the
machine's decision and not a disk's.

## What free space means

`df` reports the blocks nothing currently reachable points at, which is a popcount of the free map
this format already holds whole. It is exact, it reads nothing, and **it is not how many bytes can
be written.** Three things it cannot say, all of them consequences of copy-on-write rather than gaps
in the counting:

**How much a caller can write.** Writing one byte of an existing file spends a new block for the
data, a new block for every pointer node on the path down to it, and a new block for a page of the
object table. A hundred megabytes free followed by a write of a hundred megabytes failing is the
ordinary case, not a bug -- it is the standard copy-on-write complaint and it is true here.

**What deleting will give back.** A block a snapshot still points at stays marked after the file
that used it is removed, because the snapshot is what "keeping it as it is now" means. So `df` after
`rm` may not move at all until `forget`.

**Where it is this instant.** The map is the committed one, so blocks this transaction has claimed
are already gone from it and blocks it has freed are not yet back -- the previous checkpoint still
points at those. It lags by at most one commit, and in the direction of reporting less room than
there is.

It is reported anyway, because "how full is this volume" is a real question and this is the honest
answer to it. What it is not is a promise about the next write, and `df -v` says so.

## What is not here

Named so that their absence is a decision rather than an oversight.

**Compressing on the way in.** A file written to a mounted volume is stored as it was given. Doing
otherwise means compressing at writeback, which is the one place a format may not fail, and deciding
what to do when a rewritten chunk no longer fits where it was.

**Small files inlined in their headers.** A symlink and a one-line configuration file each cost a
whole block. Forty spare bytes in the header would hold neither, and a header wide enough for a path
is a table with half as many entries per block.

**Names for the toybox commands.** Upstream reaches each of its commands through a symlink to the
one multicall binary, and the port generates a shell function apiece instead. The format can hold the
links now; what is left is the shell finding them and the binary being entered under the name that
was used, which is a change to the port rather than to any of this.

**Making a symbolic link.** They can be read, followed, and put in an image by the host writer, and
the write path can make everything else. What is missing is a way to ask: `Directory.create` says
file or directory and has no third answer, so this is a line of schema rather than anything the
format lacks.

**Mounting a snapshot.** One can be taken, listed and forgotten, and the root it names is on the
volume and kept intact. Reading it means standing a second mount up over the same device with that
root instead of the checkpoint's, which is a change to how a file system service is asked for a mount
rather than anything the format lacks.

**A writable clone.** Which is what a container that starts from a snapshot and diverges actually
wants: a snapshot promoted to a root of its own, allocating against the same volume. The format holds
everything that needs -- a root is a root -- and what is missing is a second current checkpoint,
which is a larger change than either of the two above.

**A hash index on directories.** Lookup is a scan of a cached listing.

**Cross-directory rename.** `Directory.rename` is within one directory and answers `kInvalid`, which
reaches a caller as `EXDEV`. That is the namespace's constraint rather than the format's and it does
not change here.

**Quotas, `atime`, extended attributes, hard links.** Nothing records when a file was read. A name
refers to an object and no second name may.

## Phases

| | | |
|---|---|---|
| 0 | This document | done |
| 1 | `Block.flush` and `VIRTIO_BLK_T_FLUSH` | done |
| 1b | The partition type, and a partitioned disk per volume | done |
| 2 | The read path: checkpoints, the object table, the pointer trees, directories -- `probe`, `list`, `extent`; holes in the fill loop | done |
| 3 | `tools/mkdesktopfs.py`, with `--check`; `/Desktop` mounts desktopfs read-only | done |
| 4 | Symlinks and the executable bit, through `Entry`, the schema and the walker | done |
| 5 | The write path: `allocate`, `truncate`, `create`, `remove`, `rename`, and the commit | done |
| 6 | Snapshots: the snapshot table, retained roots, `FileSystem.snapshot` | done |
| 7 | Snapshot reclaim: mark and sweep over the live roots | done |
| 8 | A seal over the install: SHA-256 in the superblock, verified at mount | done |
| 9 | Compression, on the byte-producing entry point `files.md` anticipates | done |

Phase 1 is first because everything phase 5 claims about crashing rests on a barrier that does not
exist yet, and because rearranging the images touches the build rather than the format -- which is
much easier to do while there is still only one format in it.

Phases 2 and 3 are one piece of work split where it can be committed rather than where it divides:
the reader has nothing to read until the writer exists, so the host tool and the read path are
written against each other, and `--check` is the only oracle either of them gets. A bespoke format
has no `e2fsck` to be judged by, and that is the strongest argument against having written one --
answered by making the checker part of the first delivery rather than a thing to add later.
