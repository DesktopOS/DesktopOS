# Volumes and desktopfs

The Volumes service discovers partitions on block devices. VFS probes their
filesystems and mounts recognized volumes. Desktopfs is the native copy-on-write
format; FAT supports boot and removable media, and ArchiveFs exposes the in-memory
bootstrap archive. `/tmp` has no volume; see [Temporary files](files.md#temporary-files).
See [files.md](files.md) for paging and filesystem service APIs. A desktopfs volume can be
[encrypted](#encryption), the user volume included; [encryption-proposal.md](encryption-proposal.md)
proposes the rest of encryption, and [desktopfs-format-proposal.md](desktopfs-format-proposal.md)
the rest of the format's version 3.

## Desktopfs layout

The format uses 4096-byte blocks. [desktopfs.h](desktopfs/desktopfs.h) and the host
writer [mkdesktopfs.py](../tools/mkdesktopfs.py) define the on-disk layout.

| Location | Contents |
|---|---|
| Block 0 | Superblock: geometry, label, UUID, how pointers check their blocks (XXH3, or SHA-256 on a [sealed](#compression-and-sealing) volume), the [mirror distance](#mirrored-metadata), flags, of which there is one, for a [user volume](#the-system-and-user-volumes), and optional seal |
| Blocks 1–4 | Rotating checkpoints: generation, check, the features the volume uses, the first block of its [intent log](#the-intent-log), how far a [conversion](#converting) to another key has got, what the newest [snapshot](#snapshots) alone holds and a [revert](#reverting) the next mount makes, the headers of the object table, object map, free-space bitmap, snapshot table, the live volume's dead list, the [kept list](#removed-open-files), and the [shared-block table](#clones), and on a [replica](#sending-and-receiving), the volume it copies and the stream it is part way through receiving |
| Blocks 5–8 | The key area: what unlocks an [encrypted](#encryption) volume, in the clear, and zeros on any other |
| The last nine blocks | The same root area reversed: the superblock in the last block, then the checkpoint slots and the key area |
| Objects 0 and 1 | Never allocated |
| Object 2 | Root directory |
| Remaining objects | Files, directories and symlinks |

The superblock records the format version, `kVersion` in
[desktopfs.h](desktopfs/desktopfs.h). A volume written in any other version is
refused when probed, with an error naming both versions. Nothing converts between
versions, including a persistent data volume: changing the format means
reformatting it. A checkpoint records the features the volume uses, and a mount
refuses a volume using one it does not know: `kFeatureMirrored`, for
[mirrored metadata](#mirrored-metadata), `kFeatureConverting`, for a volume part way through
[converting](#converting) to another key, `kFeatureReverting`, for one that is to
[revert](#reverting) to a snapshot when next mounted, `kFeatureNamesLogged`, for an [intent
log](#the-intent-log) that may hold records of names, `kFeatureShared`, for one whose files
[share blocks](#clones), and `kFeatureReplica`, for a [replica](#sending-and-receiving), which
only receiving writes.

The root area is kept twice so a bad sector in one copy leaves the other. Probing
reads block 0, and reads the superblock's copy in the partition's last block only
when block 0 cannot be read or carries the magic with a check that does not match:
every writable volume fills its partition, since mounting one [grows](#growing) it to,
and an earlier volume's copy can outlive the partition being formatted as something else. Every commit writes its checkpoint
to the same slot in both copies before one barrier, and a mount takes the highest
generation whose check matches among all eight slots.

A pointer contains a block number, a 128-bit check of the block, its *birth*: the
generation of the commit that first published it, so exactly the checkpoints from its
birth on can name it (see [Snapshots](#snapshots)), and the generation of the key the
block is [encrypted](#encryption) under, zero for one in the clear. Block numbers and births are 48 bits, with
sixteen bits of flags above the block number, which say whether the block has a [copy](#mirrored-metadata) and how a
[compressed chunk](#compression-and-sealing) is stored, and the key generation above the birth.
The check is XXH3-128, as `xxh128sum` computes it, or on a sealed volume SHA-256,
of what the block holds before any encryption, and every read compares it, page fills included (`Format::checkRead`). A
pointer is 32 bytes, and a pointer block holds 128 of them. An object has a 128-byte
header and a radix tree. Object n's header is at byte offset n × 128 within the object
table, whose own header, like those of the volume's other structures, is in the
checkpoint. Those structures are therefore in no object table, so no snapshot keeps
them.

An object's header holds its type, tree depth, flags, mode, length, modification and
creation times in nanoseconds since the epoch, its root pointer, and how many data blocks it
holds ([allocated blocks](#allocated-blocks)). It
also names its *parent*, the directory holding its one name, which a move rewrites in
the same step as the two directories; the root names itself. Four generations record
the commit that first published the object, the last that changed its
bytes or anything of it, and the last that gave it another file's tree, by an
[exchange](#exchanging-contents), zero for one never given one. Each commit stamps them as it
takes what it publishes, and the host writer gives the first three generation 1.

The table is a dense array indexed by object number. A commit rewrites only the
table blocks holding a slot it changes (see [What a commit writes](#what-a-commit-writes)).
The *object map* holds a bit for each number, set when its slot in the table the
checkpoint names is filled, and for 0 and 1, which never are; a commit rewrites the
map blocks holding a bit it changes. Mount reads the map, a block for every 32,768
numbers, to find the numbers earlier mounts left free, rather than the table. Removal
frees the number as well as the blocks: `create` takes the lowest free number, and
commit drops any run of free numbers off the end of the table. A number may be
reused by the transaction that freed it, and reused numbers mean an inode identifies
a file only while that file exists.

With zero pointer-node levels, the root names one data block. Each additional level
multiplies capacity by 128: 4 KB, 512 KB, 64 MB, 8 GB, 1 TB and 128 TB. Zero block
pointers represent holes. A hole has a length and reads as zeroes; it is distinct
from a zero-length extent at end of file.

Directories contain eight-byte-aligned variable-length records that do not cross
block boundaries. Zero record length ends a block; zero object identity marks a
removed record. Listings skip removed records and references to absent objects.
DesktopFs reads a directory's records once and keeps them, with where each is and an
index of names with case folded (`DesktopFormat::Listing`), so a lookup does not scan
them and a change reads nothing. A removed name's record becomes a hole and a new one
goes after the last, in a block of its own when it does not fit, and only the blocks a
change touches are written. Once holes are half of a directory, it is packed afresh.
Changes to one directory are made one at a time; see `naming_`. A rename packs both
directories afresh. There is no name index on disk: a directory is read whole the
first time it is used.

Names are UTF-8: `Directory.create` and `Directory.rename` refuse any other name with
`kIllegalSequence` (`EILSEQ`), on every format. They are matched by Unicode simple case
folding ([name.h](../user-include/filesystem/name.h)), so a directory may not hold two that
differ only in case; listings report the spelling that was stored. `Directory.create`
refuses such a name, and the host writer enforces the same rule when it places an
entry and when `--check` reads an image back, since nothing on a sealed volume takes
the runtime path.

### Growing

A writable volume on a partition at least a root area longer than the volume grows to fill it when
it is first mounted, before it is served (`DesktopFormat::grow`, from `verify`). A sealed volume, a
snapshot, a replica, one part way through [converting](#converting) and one mounted
[locked](#locked-volumes) do not grow; nor does an encrypted volume whose key area cannot be read.

Growing writes in this order, so a stop anywhere leaves one volume or the other:

1. The new root area's key area, a copy of the newer of the two, and its four checkpoint slots,
   zeroed, since what the blocks held before could pass for a checkpoint.
2. A commit whose checkpoint goes to the new root area alone, naming a free map of the new size in
   which the old root area is free. The old root area stays in use in memory, so the commit writes
   nothing over it.
3. The superblock naming the new size: the copy at the new end, a barrier, block 0, and a barrier.
4. A commit to both root areas, once the old root area is free in memory too.

Until block 0 is on the device, a mount reads the old size, whose root areas the steps before left
alone, finds the volume as it was, and grows it again; after, it finds the checkpoint at the new
end. The mirror distance stays as the volume was made. `desktopfs-crashpoints --grow` checks every
stop of a grow ([fuzzing.md](../fuzzing.md#growing)).

## Mirrored metadata

A volume's metadata is written twice: the volume's own structures, directories, link targets, and
every node of every tree but those just above a file's data. A file's data and those lowest nodes
have one copy, as ZFS's `redundant_metadata=most` keeps them: they are nearly all of what a commit
writes for a file changed in place, and losing one loses at most 512 KB of one file. So do the
intent log, which lasts until the next commit, and the root area, which has its own copy at the
other end of the volume. A sealed volume mirrors nothing, since it is written again rather than
repaired. [desktopfs-format-proposal.md](desktopfs-format-proposal.md#mirrored-metadata) compares
other systems.

A block's copy is at its *partner*, the block with the superblock's mirror distance flipped,
`block XOR D` (`partnerOf` in [desktopfs.h](desktopfs/desktopfs.h)). `D` is a power of two fixed
when the volume is made: 512 MB on a volume of 2 GB or more, and on a smaller one the largest
power of two no more than a quarter of it (`mirrorDistance` in
[desktopfs.cpp](desktopfs/desktopfs.cpp), and `mirror_distance` in
[desktopfs.py](../tools/desktopfs.py)). An empty volume's blocks past its root area are its
first metadata, and they and their copies have to fit below the root area at its end, so a volume
under 64 blocks or over 16 TB, whose free map alone is longer than 512 MB, has a distance of zero
and mirrors nothing. The copies of a run of blocks that lies inside one aligned stretch of `D` are a
run too, so they take no more requests to write than the blocks do. A pointer to a mirrored block has
`kPointerMirrored` in its flags, and the checkpoint records `kFeatureMirrored`, which a build that
does not know it refuses rather than freeing blocks and leaving their copies marked used.

Allocation for metadata takes a free block whose partner is free too and marks both
(`DesktopFormat::takePair`), searching from where `take` would. Where no pair is left the block
gets one copy and a pointer without the flag, and keeps it until the block is replaced. Otherwise
the two count as one block: freeing a pointer frees both, and the lists of blocks freed, the dead
lists and the kept list among them, hold each as an entry of its own, so forgetting a snapshot and
discarding treat them as any other blocks. A commit's reserve for its own blocks counts each of
them twice. The copy holds the block's bytes as stored, encrypted under the block's number rather
than its own, so it decrypts and checks against the same pointer, and both are written before the
commit's first barrier.

A read of a mirrored block that does not match its pointer, or cannot be read, reads the copy and
logs a warning (`DesktopFormat::readBlock`). It does not write the damaged copy again: by the time
a read finds one, the pointer it was given may name a block a commit has since freed and something
else reused, so the [scrub](#scrubbing) does, finding the block again from the checkpoint while no
commit can finish.

The host writer mirrors as the running system does, taking each pair from its cursor on.
`--check` checks both copies and reports a damaged one, and `--read` and `--update` read a block
that does not match from its copy. `readsFromCopies`, in the suite's `useFormatting`, commits a
file on `Format.disk`'s volume, withdraws the volume and spoils the root directory's block on the
device, and checks that the directory still lists the file from its copy and that the file reads
back as written. A spoiled block of a file's data has no copy, and reading it fails
([reads that fail](files.md#reads-that-fail)).

What it costs was measured with `tools/run.py test aarch64 --headless --fresh --command-line
measure=fsync,manyfiles --tests measureFsync,measureManyFiles` on 2026-11-24, under
Hypervisor.framework on an Apple M4 Mac mini, twice on a volume made with mirroring and three
times with the host writer's distance made zero, where the device is a file on the host. `fsync`'s
medians were alike within the runs' spread: a commit replacing a 1 KB file took 2.33–2.39 ms
mirrored and 2.36–2.70 ms not. DesktopFs's processor time rose by 1 to 2% making 20,000 files,
4.01–4.06 s against 3.97–3.98 s, and by 5% creating and removing a file among them, 309–310 µs
against 292–296 µs. Writing to that device is cheap.

## Scrubbing

A *scrub* reads every block a volume's checkpoint and snapshots reach and checks it against the
pointer naming it, both copies of a mirrored block, and writes a copy that does not match again
from one that does ([scrub.cpp](desktopfs/scrub.cpp)). The copy is written in place: the two hold
the same bytes as stored, so what is written is what the checkpoint already names. Each piece of a
pass holds `committing_`, and only a commit makes a block a checkpoint names free for reuse, so
nothing can take a block a piece reads and write something else there meanwhile; between pieces
anything may change, and each piece finds its way again from the checkpoint as it is then.

A pass goes over the roots oldest first: each snapshot, then the live volume, whose own structures
come first: the free map, the object map, the snapshot table, the dead and kept lists, the
shared-block table, and every
snapshot's dead list. A block is in every checkpoint from its birth until the volume stops using
it, so a root's pass skips every node and block born no later than the snapshot before it, which
that snapshot's pass went over, and skipping a node skips what it names, since no node is born
earlier than its children. Each block is read once a pass. Reads go through the reader's
background buffers: past its cache, so they read the device itself, and through its second
connection, so a fault does not wait behind them and `Reader::quiet` does not count them. A piece
is about 1,024 blocks, 4 MB, which is the longest a commit or an `fsync` waits for one.

A pass reports how many blocks it read, how many copies it wrote again, how many blocks no copy of
which matched, with what each held (a file's path, found through each object's parent, and the
bytes lost, or which structure), and how many blocks of metadata have one copy. Those are left as
they are: whatever rewrites one next gives it a pair, if one is free. A pass that finds damage it
could not repair sets `kCheckpointDamaged` in the checkpoint, every mount logs it, and `--check`
notes it, until a whole pass finds none. A pass frees nothing. On a mounted volume a block can be
in use for a commit's span before any checkpoint names it, as a directory's new block is, so
telling a block nothing will name from one of those needs the volume unmounted, which
[repair](#repairing) is for.

`fsck VOLUME` ([fsck.cpp](../apps/disks/fsck.cpp)) asks for a pass at once through `Vfs.scrub`,
which takes a mount the caller can see, as `Vfs.space` does, and `FileSystem.scrub`
([filesystem.capnp](filesystem.capnp)). The volume is written back first, and the pass is recorded
in the checkpoint with a commit. It prints the counts and the damage, and exits 1 if anything was
damaged beyond repair. A volume mounted read-only is read and checked, and nothing is written.
Given a partition, as `mkdesktopfs --list` names it, it scrubs the volume mounted from it, or checks
a [system volume that is not the running one](#the-system-and-user-volumes) against its seal.

The library also asks after each commit of the writeback timer (`scrubPass` in
[volume.cpp](../library/filesystem/volume.cpp)), and DesktopFs starts a pass in the background when
one is due: 30 days after the last whole pass, which the checkpoint records (`Checkpoint::scrubbed`),
or after the volume was made; no sooner than ten minutes after the mount, out of the way of starting
up; on a volume mounted writable; and on mains power, which it asks the Power service's
`power.status` before it starts and every minute after, stopping when the machine runs on its
battery. It waits for the volume to be quiet before each piece, as discards do, and stops for a
pass asked for meanwhile, which goes over the whole volume itself. A stopped pass goes on from where
it was when next due, within the mount. A sealed volume is not scrubbed in the background: every
read checks its blocks already, and nothing could repair them.

`readsFromCopies`, in the suite's `useFormatting`, runs `fsck` after spoiling the root directory's
block, which it writes again, and again, which finds nothing to repair; then with a file's data
block spoiled, which it reports by the file's path, exiting 1, until the file is removed. The
background schedule is not tested, since a test run ends long before ten minutes: with its
intervals shortened by hand on 2026-11-24, a pass started on the build's data volume during
`measureManyFiles`.

## Repairing

`fsck --repair PARTITION` repairs a volume nothing has mounted. The partition is named as
`mkdesktopfs --list` shows it, or by where it is mounted. `fsck` claims it from the partition
layer, which withdraws its mount, as `mkdesktopfs` does, and hands the claim to DesktopFs
(`FileSystem.repair`), which repairs the volume on it without serving it
([repair.cpp](desktopfs/repair.cpp)) and then lets the partition go, and the VFS mounts it again.
It refuses the running system's volume and the user volume, which nothing can let go of while the
machine runs, and an encrypted volume, which it has no key for. It needs the partition layer and
DesktopFs's own service, so it is run from the launcher's Run row, as `mkdesktopfs` is.

A repair:

- **Starts from the newest checkpoint that opens.** If the volume's own structures or its table
  do not read whole there, it falls back to the one before, whose blocks, if they still match
  their pointers, nothing since has reused; if no older one reads whole, it uses the newest that
  opens. The commit that ends the repair supersedes every checkpoint on the volume.
- **Goes over the volume as a scrub does,** writing damaged copies again, and keeps a bit for
  every block it reaches. To those it adds both root areas, the intent log, what replaying the log
  gave the files it names, and every block the dead and kept lists hold.
- **Frees every block marked used that nothing reaches, and marks every block reached that was
  marked free.** Nothing else has the volume, so a block nothing reaches cannot be one a commit is
  about to name, as it can on a mounted volume.
- **Makes the object map agree with the table.**
- **Puts back every object no directory names.** A directory whose records do not read is written
  again holding the objects whose headers name it as their parent, each named `#` and its number,
  which is its inode. Any other object goes in its parent, named so too, or in `Lost files` at the
  volume's root when its parent is gone.
- **With `--holes`, makes a file's damaged data holes,** so the rest of the file reads and what was
  lost reads as zeros.

One commit writes all of it, recorded as a whole scrub. `fsck` prints what was found and done, and
exits 1 if damage is left.

On the build machine, `tools/mkdesktopfs.py --update IMAGE --repair` repairs an image by writing
it again from what its live tree reads, as `--update` writes one: from an older checkpoint if the
newest's object table does not read, with directories that do not read holding their objects by
number, objects no directory names in their parents or in `Lost files`, and damaged file data as
zeros. It keeps no snapshots, and what the intent log holds is lost, which it says.

`readsFromCopies`, in the suite's `useFormatting`, spoils both copies of the root directory's block
of `Format.disk`'s volume, which then does not mount, since its root does not read. `fsck --repair`
puts back its three objects by number, which the test names again by their inodes, and `fsck`
finds nothing after. [mkdesktopfs_test.py](../tools/mkdesktopfs_test.py) checks the build
machine's repair.

## Transactions and free space

Changes allocate replacement data and pointer blocks. The prior checkpoint remains
usable until a new checkpoint and its dependencies are durable.

**A block freed by a transaction must not be reused by that transaction.** The old
checkpoint may still reference it. Replaced blocks are withheld from allocation
until commit completes.

A commit therefore needs free blocks of its own. It writes only what changed and the
nodes above it, and what it may need is bounded by that: a path of nodes above each
lowest node over a block changed in each changed object, but no more than its whole tree
([Block lists in memory](#block-lists-in-memory)), plus the whole object table and
free map. Allocation for data and directories leaves that many free, so a commit
cannot fail for want of space. A commit that
could would leave everything the transaction freed withheld for good. When nothing
else is left and the transaction has withheld blocks, allocation commits and tries
again. That is what lets a file be overwritten on a volume with less free space
than the file: the new contents go into the blocks the truncation freed. A removal
may use a small margin of the kept-back space, so a full volume can still delete.
Commits are serialized, since the writeback timer and an explicit flush can ask at
once. See `DesktopFormat::obtain` in
[desktopformat.cpp](desktopfs/desktopformat.cpp).

**A file's data is placed in runs.** Every run of contiguous blocks is a request to
the disk when the file is read, so each block of a file's data goes first to the
block after the one before it in the file (`DesktopFormat::takeNear`). When that is
taken, a file growing, or a write of a page fault's worth or more, starts a new run at
the start of a free run of at least 1 MB: the next after where the file stopped, or
for a new file the next past the megabyte ahead of the block data last took, and
never one starting in that megabyte, so two files written at once each have room to
grow before they meet. A small rewrite inside a file, as a database makes, takes the next free block
instead, leaving long free runs for files that need them. Writeback takes a file's blocks, knowing
how long a run it writes ([Writing a file](#writing-a-file)), so a file written in order, a little
at a time or not, lies in order. Commits take their blocks
one after another from a cursor of their own (`take`), passing over the megabyte
after the block data last took while anything else is free, so they do not land in
the path of a file being written. Neither position is stored: a mount starts
both at the volume's start. A file written before this placement, by blocks taken
one after another across everything allocating at the time, can lie in runs of a
few blocks: reading Chromium's code on the laptop took requests averaging at most
about 40 KB (a cold launch, x86_64 production, 2026-11-22), which points to runs
that short. Rewriting such a file lays it out again. A fill reads all of a range's
runs in one `Block.read` either way.

**A checkpoint is the volume at the instant its commit started.** Commits are not
serialized against anything else: every other call runs while one writes. So a
commit takes what it publishes before it writes anything (each changed object's
header and block list, the blocks those changes freed, and the table's length) and
clears those objects' changed marks then. A change made while it writes is still
marked afterward and belongs to the next commit, and a block freed then stays
withheld until that commit too, since the checkpoint being written may still name
it. A file written back during a commit is therefore published by the next one,
never with its new length over blocks that hold none of its bytes. An
object removed during the commit that publishes it leaves the tree that commit
builds for the commit to free. See `DesktopFormat::Transaction` in
[desktopformat.h](desktopfs/desktopformat.h).

**Every file and directory a checkpoint holds has a name in it.** A new object exists
before the directory record naming it is written, so a commit that starts in between
publishes its slot cleared and its blocks free, and leaves it for the commit that
publishes the name. Removal clears the object in the same step that follows the
directory's change, with nothing awaited between them.

**A rename moves a name in one step.** `rename` reads the records of the directory
it takes the name from and, for a move, of the one it gives it to, and writes each
one's new packing into new blocks before installing either. It then installs both,
and orphans or frees whatever a replaced name held, with nothing awaited between
them, so a checkpoint has the name in exactly one directory, and has either the
replaced object under that name or the renamed one. Each directory is still
rewritten whole, as for any other change. See `DesktopFormat::rename` in
[desktopformat.cpp](desktopfs/desktopformat.cpp), and
[Renaming and moving](files.md#renaming-and-moving) for what the library checks
first.

### Writing a file

A file's data never goes where anything may still read it. `File.allocate`, which `write()` asks
before it stores and a store through `mmap` asks at its first fault, takes no block: desktopfs sets
one aside for each page it grants that has none set aside yet (`Object::reserved`), a count that
the free space reports and every other allocation leaves alone (`DesktopFormat::setAside`). So a
full volume is ENOSPC at `write()`, rather than a refused fault that kills the process, and never
at writeback, which has nowhere to report it. The library remembers granted runs until writeback
collects them or a length change drops them, and grants a page in one again without calling the
format.

Writeback places what it collected. For each run of pages it asks `Format::place` for new blocks,
as many in a row as are free, writes the run there, and reports it written (`Format::wrote`),
which puts each block in place of the one the file had, with the check of what it holds, and
frees the one it replaces once the next commit no longer names it. So no block is written twice:
a page granted again goes to new blocks at its next writeback, and every block a file names holds
what was written to it. A read before writeback reads the block the page had, or zeroes for a
hole. A transfer that fails leaves its blocks placed, and its retry writes them again.

A block placed and not yet written, and one written since the commit under way took what it
publishes, is in no checkpoint, so the map a commit writes leaves it clear, and a volume stopped
then has nothing using it. A volume stopped at any point therefore holds, in every block its
latest checkpoint names, what that checkpoint hashed: a write neither committed nor recorded in the
[intent log](#the-intent-log) before the stop is lost, not torn.

Writeback, a change of length and the release of a removed file each hold the file's write lock in
the library, so no transfer is under way to a block a change of length lets go of. Shrinking a file
frees what lies past its new end, what was placed or set aside for it among that, and writes its new
last block again, to a new block, with what lies past the end cleared, so the old bytes do not come
back if the file grows. Growing leaves holes, which read as zeroes and cost nothing until written,
and keeps the last block, whose slack the library writes back as zeroes.

Write permission is granted only for pages within the file's length. The kernel extends a write
request over the present pages after the faulting one, and after a truncation those include the old
contents' pages past the new end. They are refused, and fault again if the file grows over them.
Growing a file drops no grant on a format that backs whole pages (`Format::allocatesPages`, which
desktopfs is), since the page the old length ended in is backed to its end; on another it drops the
run over that page, writing the file back first. A dropped run's clean pages lose their kernel
grants too (`pagerRevokeWrites`), since a granted page is written without asking and writeback
collects only the runs the library remembers.

When setting a block aside finds the volume full, the library writes the file back and tries once
more, which places the file's pages, and the commit that setting aside then makes frees the blocks
they replaced. A page granted and never written keeps what was set aside for it until the file is
shortened past it or let go of, even once its grant is
[taken back](files.md#holding-writers-back), so granting it again takes nothing more.

`tools/run.py test aarch64 --headless --fresh --command-line measure=writes,fsync --tests
measureWrites,measureFsync`, on 2026-11-24 under Hypervisor.framework on an Apple M4 Mac mini, timed
this against blocks taken at `allocate` as before: `write()` of 4 KB took 23 µs a write either way,
and of 64 KB 34–37 µs against 35–36 µs; `fsync`'s medians were within a few percent of each other;
writing back and committing 32 MB varied from run to run, by up to tenfold, more than between the
two.

At a flush point, the filesystem:

1. Writes collected dirty data to its allocated blocks.
2. Writes changed pointer trees and the free map.
3. Flushes the block device.
4. Writes the next checkpoint slot, in both root areas.
5. Flushes the device again.

The first flush ensures a durable checkpoint cannot point at unwritten data. A
failed barrier must prevent commit. A commit that fails before step 4 gives back
every block it took, which nothing names, and leaves its changes to the next. One
that fails at step 4 or 5 may have left its checkpoint on the device or not, and a
mount takes whichever it finds, so from then on the volume writes nothing: every
change, `fsync` and commit fails until it is mounted again, as Btrfs and XFS stop
writing after a failed metadata write. `fsync` of a file or directory with changes the
last commit does not hold and the [intent log](#the-intent-log) cannot record, a
volume-wide `FileSystem.flush`, the writeback timer and clean teardown drive this
process; see [Flush cost](#flush-cost). The
volume-wide flush is what `Vfs.flush` reaches on every mount, and `sync()` and the
Power service are its callers; see [power.md](power.md).

Mount reads the checkpoint slots and selects the highest generation with a valid
check, then applies its intent log. Torn checkpoint writes can fall back to the
preceding committed state, and that checkpoint's log.
Pointer checks detect damaged referenced blocks, and a damaged block of metadata is
read from its [copy](#mirrored-metadata); a damaged block of a file's data is an
error. The host tool's `--check` validates images.

### What a commit writes

A commit writes the nodes above what changed, the object table blocks holding a slot
that changed, the end of the live volume's dead list, and the free map blocks whose
bits changed, each into a new block, and frees the blocks they replace. It neither
reads nor writes the rest of any tree.

So that it need not read them, every tree a commit may rewrite is held in memory down
to the pointers above its data: an object's while its block list is loaded, which any
change to its blocks loads, and the volume's own structures' from mount. For an
object, the commit rewrites the node above each block whose pointer changed and the
nodes above those up to the root; where the tree got shorter, the nodes its new end
falls in, whose slots past the end it clears; and where it got deeper, new nodes above
the old root. It frees what those replace and every node past the new end. A node
left holding nothing but holes becomes a hole, which reads as zeroes, so a tree can be
sparse above its data. See `DesktopFormat::plan` in
[desktopformat.cpp](desktopfs/desktopformat.cpp).

The object table is a tree like any other, whose data blocks hold 64 slots each. A
commit reads back each table block holding a slot it publishes, writes it to a new
block with those slots replaced, and rewrites the nodes above it. With a snapshot
held, it adds what it and the changes it publishes stopped using that the snapshot
may hold to the end of the live volume's dead list, reading back the block the list
ends part way into.

The free map describes its own blocks, so writing it changes it. A commit rewrites the
map blocks with a bit changed since the last commit wrote the map, those with a bit it
clears, and those in which the last commit's map has a bit clear that is still set in
memory, such as a block placed for writeback, which may have been written since. The blocks
it takes for those and the nodes above them are bits in the map too, as are the blocks
they replace, and the map blocks holding those bits have to be rewritten as well. So it
decides in one pass that nothing interrupts: it reserves and marks blocks for the map
blocks found so far, adds the map blocks that this changed, and repeats until a round
adds none. Rounds only add, so the pass ends, at worst with the whole map, which is
what a commit keeps space for. See `DesktopFormat::publishMap`.

With `log=info,DesktopFs=debug`, each commit logs its generation, how many objects it
published, and how many blocks of trees, table, dead list and map it wrote.

### Block lists in memory

A changed object's block list, and each level of its tree, is held in runs of 128
pointers, the run one node of the level above covers, and a run of nothing but holes
is not held (`desktopfs::Pointers` in [pointers.h](desktopfs/pointers.h)). So a sparse
file costs memory for the blocks it stores and not for its length: a pointer is 40
bytes in memory, about 5 KB for each 512 KB of a file that holds anything. A disk
image a terabyte long that holds a few gigabytes costs what those gigabytes do.
Shortening, punching, cloning and removing go over the pointers held, not the length.

What a commit keeps back for an object (`DesktopFormat::treeNeeds`) is a path from the
root for each lowest node above an index changed, placed for writeback or set aside since
the last commit, and two paths more for its end moving and its tree getting deeper, but
no more than its whole tree. The lowest nodes are counted as indices are marked: one each
time an index falls under another lowest node than the index marked before it, from when
the object last had nothing marked (`DesktopFormat::marking`). A run of indices costs a
path for every 128 of them, and indices strewn across a sparse file one path each. An index
is counted once on its way from set aside to placed to changed, and an object with only blocks
set aside is counted too, so what is kept back when a write is accepted is still enough when it
is written back.
Allocation adds these up only once the volume is nearly full. Until then it uses a bound
that counts such changes across the volume as they are made (`marks_`), which a commit
counts afresh.

Loading a file reads its tree, and its pointers too unless they fill more than 16 runs
(`kHeldRuns`) and the file is not compressed. A run not held is read back before
anything in it changes (`DesktopFormat::ensure`), and a read of a block in one asks the
run's node. Once a commit has published a file holding more than 16 runs, the file lets
go of every run with nothing changed, placed or set aside for writeback since
(`DesktopFormat::letGo`). Such a file costs what changed in it since the last commit,
and the level of its tree above the pointers: 40 bytes for each 128 blocks it stores,
about 80 MB for a terabyte written whole. A conversion keeps the runs of the object it is
going over from where it has reached. Directories, links, compressed files and files of
up to 16 runs keep their lists until the volume is unmounted, but for those a
[conversion](#converting) or a [receive](#replicas) loaded and lets go of again.

Removing, shortening, punching or cloning a file reads back every run of what it frees
or shares, and holds them until the next commit at most. Freeing a file written whole
therefore holds about 1% of its length for a while: 10 GB for a terabyte. Giving the
blocks back from each node as it is read would avoid that; it is not built.

### Allocated blocks

An object's header records how many data blocks it holds, its holes not counted, which is
what [st_blocks](files.md#allocated-size) reports. It is kept at bytes 104–111 as one more
than the count, and zero there means no count. The host writer and the formatter
([formatting a partition](#formatting-a-partition)) record one for everything they write. A
build that does not count writes zeros there, so a header it rewrote reads as having no count,
never as a count gone stale.

A loaded block list keeps the count (`Pointers::count`) as pointers change. A run let go of
keeps its blocks in the count, so the count covers runs not held. Changes happen only in runs
that are held, which is how shortening and punching know what they free. Each commit records
the count of the list it publishes in the object's header. Loading an object whose header has
no count counts it: from the pointers when loading read them all, or else by reading each node
above the data, one read for each 512 KB of the file's length that holds anything. A file not
loaded since its header lost its count is reported as holding a block for each its length covers.

A block placed for writeback joins the count once writeback has written it (`wrote`), after
which the volume asks the format for the count again (`Format::allocated`). Until then a write
into a hole is not counted, and a block set aside for a write is not either.

### The intent log

`fsync` asks for one file, but a commit writes the paths to every change on the
volume, behind two barriers. So a file is made durable by a record in the intent log
instead, when records can say everything that changed: its length, time, flags and mode,
and each data pointer it changed since the checkpoint, as a commit would publish
them, after every change to names made since the checkpoint that no record holds yet
(`DesktopFormat::logLocked`). The records are written in one block, then the
device flushes once. A change to names is one of:

- a file made, in a directory or as a [draft](files.md#safe-saves) that nothing names
  (`kLogMake`);
- a file's name removed (`kLogRemove`), as `unlink` of a file does;
- a file's name renamed or moved, replacing a file's or none (`kLogRename`);
- two files' contents [exchanged](#exchanging-contents) (`kLogExchange`).

The volume keeps them in memory as they are made, in order (`journal_`), and every record written
goes after them, so a replay meets each file as it was when its record was written. A commit takes
them with what it publishes. `fsync` of a directory writes them alone, and is answered once every
change to the directory is among them; a file made, renamed over another and synced costs one block,
as saving through a draft does. `fsync` of a file nothing names, a draft or one removed while open,
does nothing, since nothing names it after a stop. Anything else commits:

- a record that changes to names would have to go before, from a change to names no record says
  until the next commit: a directory's `fsync`, and a file's while changes to names wait to be
  recorded. Those changes are a directory or a link made, removed or renamed, and a time or mode set
  on one. A file's record with no changes to names waiting is written alone, since replaying it
  needs none of them and `fsync` of a file promises what it holds, not names (`Format::sync`);
- a record naming an object that neither the checkpoint holds nor a record before it makes, as an
  exchange with an orphan made before the checkpoint would, which also breaks it so;
- a compressed file;
- records of more than one block, as a file with more than about 100 changed blocks has;
- a volume too full to take the log's next block.

Each checkpoint names the first block of its log, which the commit writing it took
and marked used in the map it wrote. A log block holds a header, then records, each
starting with its kind, the object it is of and what that kind keeps, a file's data
record its pointers and the others the names they change
([desktopfs.h](desktopfs/desktopfs.h)). Every checkpoint this build commits records
`kFeatureNamesLogged`, so a build that would stop replay at a kind it does not know, losing what
fsync made durable after it, refuses the volume. The
header carries the checkpoint's generation, the block's place in the log, the block
the next one goes to, which is taken before this one is written, and a check.
Each block is written once, to the block the one before named, so a torn write fails
its check and ends the log there. A commit frees the blocks of the log before it,
since it publishes everything they recorded: records are written holding
`committing_`, so none is written while a commit is. Writing a record does not free
anything, so a block a record names cannot be reused before the commit that
publishes it (see `give`).

Mount follows the newest checkpoint's log while each block carries that generation,
its place and a matching check, and applies each record as the call that made it did
(`DesktopFormat::replay`): a file's data as truncation and writeback would leave it, what lies
past the new length freed and each pointer put in place of the one there; a name made, removed or
renamed in its directory, writing the directory's new blocks, which nothing commits until replay is
done; and two files' contents swapped. A file left named by nothing, removed, replaced or a draft
never named, is freed once replay is done, since nothing has it open. A record's
data was written before it, with no barrier between, so a volume stopped before the
barrier may hold the record but not the data. Replay checks each data block against
its pointer's check and stops at the first that does not match: that fsync never
returned. It also stops at a record that what came before does not allow, such as data for
anything but a file or a name its directory does not hold,
and says so. What it applied stays in memory, marked changed, until the next commit
publishes it, and a mount before then applies it again. Until then the log goes on where
replay reached its end, and what replay made is not journaled, since the log holds it
already. The blocks after the first, and the data the records name, are free in the
checkpoint's map, so replay reads the whole log and takes all of them before it applies
the first record: the directories' new blocks come from what that map has free too, and
must not land on anything a record names.

[mkdesktopfs.py](../tools/mkdesktopfs.py) counts a log's first block among the
volume's own structures, `--check` notes records, and `--update` refuses a volume
whose log holds any, since rebuilding it from the checkpoint would lose them: mount
it once first. The suite's `useFormatting` writes and syncs a file in place, grown
and shortened on its scratch volume, withdraws the volume without a flush by claiming
its partition, and checks that the mount made afterward reads what the last `fsync`
left (`keepsWhatFsyncLogged`); and saves a file through a draft, makes one, renames, removes and
renames one over another, syncs them and the directory, and checks the same
(`keepsWhatNamesLogged`). On the build machine, `desktopfs-crashpoints` mounts every volume a stop
could leave behind a random workload's writes and flushes and holds each to what the workload's
commits and fsyncs promised ([crash points](../fuzzing.md#desktopfs-crash-points)).

### Exchanging contents

`DesktopFormat::exchange`, which `File.exchange` reaches ([files.md](files.md#safe-saves)), swaps
two files' block lists, trees and the indices changed since they were last published, with their
length, modification time and the header flags that say how the tree is stored, under
`committing_`, so no commit is publishing either meanwhile, and with nothing awaited between the
two, so a commit takes both or neither (`swapContents`). Each keeps its number, birth, parent,
mode and creation time. Both are marked as rewritten, which advances their `contents` generation
([File versions](#file-versions)), and as grafted, which stamps the header's `grafted` generation
with the commit that publishes them, for a stream to tell a file that took another's blocks
([Sending and receiving](#sending-and-receiving)). Nothing is copied: a draft exchanged with a file gives it
the blocks the draft was written to, and takes the file's, which go when it is released, or wait on
a dead list or the kept list, as any orphan's do.

A [draft](files.md#safe-saves) (`DesktopFormat::draft`) is an object made as `create` makes one,
and an orphan from the start: every commit publishes its slot cleared and its blocks free in the map
it writes, and `release` frees it.

### Write throughput

Writing a new file costs, per `write()`, one round trip, a system call and a message
that is not answered. `File.allocate` grows the file, takes its blocks and supplies
the pages past the old end as zeroes, already granted, so the kernel's copy into them
(`pagesetWrite`; see [files.md](files.md#writes-and-durability)) does not ask the
filesystem. A write of more than 1 MB makes a round trip for each 1 MB. The write then
reports the range stored in a page it shares with the file system and sends the one-way
`File.reported`, after which the file system shows the new length to the file's other
descriptions, which are not shown it before the bytes are there (see [files.md](files.md#libc-descriptors-and-concurrency)). A write within
the length reports nothing. Growing a file writes nothing back unless the old end was
inside a page, whose grant the format must then extend. The data reaches the device
when the file is written back: on the writeback timer, `fsync`, the last
writable descriptor's `close`, or when the volume holds
[too much unwritten](files.md#holding-writers-back). Writeback collects up to 256 KB of a file's dirty
pages at a time, and the reader sends that to the block device all at once, in
requests as large as the device moves in one (`maximumTransfer` in
[block.capnp](../drivers/block.capnp): 128 KB on NVMe, 64 KB on VirtioBlock), since a
request costs about the same however much it moves; see `Reader::transfer` in
[reader.cpp](../library/filesystem/reader.cpp).

`tools/run.py test aarch64 --headless --tests useNamespace,measureWrites --command-line
measure=writes` writes a new file in writes of four sizes, 32 MB or 8,192 writes, whichever
is less, to `/Home` and then to `/tmp`, and logs each one's time per write and rate; see
`measureWrites` in [testsuite.cpp](../apps/testsuite/testsuite.cpp). On 2026-12-06,
under Hypervisor.framework on an Apple M4 Mac mini, over two runs, the time per write
was:

| Writes of | `/Home` | `/tmp` |
|---|---:|---:|
| 256 bytes | 20 µs | 11–12 µs |
| 4 KB | 20–21 µs | 13–14 µs |
| 64 KB | 29–33 µs | 20–21 µs |
| 1 MB | 231–243 µs | 115–123 µs |

Writes of 256 bytes take about as long as writes of 4 KB, which toybox's `cp` makes,
so the round trip rather than the copy is most of either. Closing is mostly the
transfers themselves, each then a round trip through the partition layer and the
driver, which copies through its DMA pool. Copying each write in through the kernel
rather than storing it through the file's mapping cost, in runs on the same machine on
2026-10-29, about a third of a 1 MB write to `/tmp`, where nothing else is done, and
nothing measurable on `/Home`.

### Many files

A browser's cache leaves a volume with tens of thousands of files, and neither layer
forgets a file once it has it: the format keeps every object it has loaded, with its
block list once it has changed, and the library every file it has opened, until the
volume is unmounted. So neither looks one up by walking what it holds. The format
keeps its objects by number (`DesktopFormat::objects_`), and a commit walks only
`active_`, the objects changed, being published, holding blocks placed for writeback
or not yet named, which commits prune. The library finds an open file by inode or by
directory and name (`Volume::State::filesByInode` and `filesByPlace` in
[volume.cpp](../library/filesystem/volume.cpp)), so relisting a changed directory
looks up only its open files. A write, a length or a time is given to the format with
the file's object number, which desktopfs finds the file by, rather than by reading
its directory (`DesktopFormat::objectOf`). The library reaps the channels it serves
once their list has doubled since it last did, not on every open.

After a name is made, removed or renamed, the library changes that one entry of its
copy of the directory rather than listing it again, for a format whose `create` and
`rename` give the entries `list` would (`Format::entriesAsListed`, which desktopfs is).
A rename still packs its directories afresh, and the library still finds a name by
scanning its copy. Memory still grows with every file a volume has seen.

`tools/run.py test aarch64 --headless --command-line measure=manyfiles` times opening
and closing a file, and one six directories down, creating and removing one, and appending 100 bytes and calling
`fsync`, then makes 20,000 empty files in 100 directories and times the three again,
then appends 4 KB at a time to a file among 2,000 in one directory, and creates and
removes one there, logging each
median and the processor time DesktopFs spent a round; see `measureManyFiles` in
[testsuite.cpp](../apps/testsuite/testsuite.cpp). On 2026-11-10,
under Hypervisor.framework on an Apple M4 Mac mini with QEMU 11.1.2, two runs gave:

| | Before the files | After |
|---|---:|---:|
| Making the 20,000 files | | 11.6 s, 6.0 s of DesktopFs |
| Creating and removing a file | 0.31 ms of DesktopFs | 0.44–0.48 ms |
| Appending and `fsync` | 0.08 ms of DesktopFs | 0.08 ms |

Appending 4 KB to a file among 2,000 took a median of 37 µs and 19 µs of DesktopFs a
write, in one run the same day, and creating and removing a file among them 959 µs and
411 µs of DesktopFs, against 3,570 µs and 1,551 µs before a directory's records were
kept and changed in place.

What grows in creating and removing is the directory that is done in, which then
holds the 100 others.

### Flush cost

`fsync` makes one file durable ([files.md](files.md#writes-and-durability)).
`DesktopFormat::sync` answers at once for a file with no change since the last
finished commit, its own `dirty` mark clear and no commit still publishing it, or
none since the intent log last recorded it: that commit, or that record, ended with
the device's barrier, and for a file nothing names. Otherwise it writes a record to the [intent
log](#the-intent-log), one block and one barrier, or, for what a record cannot say,
commits. A commit writes what [What a commit writes](#what-a-commit-writes) describes
for every changed object on the volume, not only the file, and flushes the device
twice: a laptop running Chromium logged commits of 15 to 35 blocks each. Closing a
written file writes its pages back and commits nothing, leaving that to the writeback
timer.

`tools/run.py test aarch64 --headless --fresh --command-line measure=fsync --tests measureFsync`
times `fsync` in five patterns on `/Home`, 200 rounds each, and logs the median, the 90th
percentile and the processor time DesktopFs spent a round; see `measureFsync` in
[testsuite.cpp](../apps/testsuite/testsuite.cpp). Three runs on 2026-11-24, under
Hypervisor.framework on an Apple M4 Mac mini, where the device's barrier is the host's flush of
`Data.img`:

| Pattern | Median | 90th percentile | DesktopFs |
|---|---:|---:|---:|
| Appending 100 bytes | 408–492 µs | 594–779 µs | 188–225 µs |
| Rewriting 4 KB in place | 359–439 µs | 428–507 µs | 100–155 µs |
| Nothing written since the last | 9–15 µs | 10–19 µs | 4–12 µs |
| Saving 1 KB through a [draft](files.md#safe-saves), as the Editor does | 430–473 µs | 542–589 µs | 99–141 µs |
| Writing a 1 KB file, `fsync`, renaming it over another | 1,519–1,672 µs | 1,653–1,836 µs | 241–253 µs |

None of them commits: each `fsync` writes one block of the intent log, a draft's with the records
of the draft made and exchanged before the file's data, and the last's with the previous round's
rename and the file made before its data. What the last spends besides is making the file and the
rename, which writes the directory's blocks again, one at a time. With `log=info,DesktopFs=debug`
the run logs a commit only between patterns. A commit after appending measured 857 µs and 128 µs of
DesktopFs on 2026-11-10: on this small volume it writes 3 or 4 blocks of trees, table and map, one
at a time, and the checkpoint, behind two barriers, where the laptop's wrote 15 to 35.

## Discarding free blocks

Every overwrite moves data to a new block, so without being told otherwise an SSD
under desktopfs would come to treat its whole partition as live data and lose the
spare space it relies on to write quickly. On a device that
[discards](../drivers/README.md#discarding-blocks), desktopfs tells it which
blocks are free. See `DesktopFormat::discardFree` in
[desktopformat.cpp](desktopfs/desktopformat.cpp).

A block is discarded only once allocation could hand it out: after the commit
that stops the previous checkpoint from naming it, which for a block a snapshot
held is the commit that forgets the snapshot. That is the point at which the block
could be overwritten anyway, so a discard loses nothing that a durable checkpoint
or a snapshot reaches. A discarded block reads as
unspecified contents, and desktopfs never reads a free one. If a bug made it read
one, the pointer's check would catch it, but nothing would recover the data.

The pass starts after the writeback timer's commit, as a task of its own, one at a
time (`flusher` and `discardPass` in
[volume.cpp](../library/filesystem/volume.cpp)), so the timer's next writeback does
not wait for it. It sends nothing until a
megabyte of blocks has been freed since the last pass, so a volume that changes a
little at a time does not send a discard for every block a commit replaces. The
first pass after mount covers every free block, unless the checkpoint mount read
says they were all discarded (below). So does a pass after more than 65536 blocks
were freed, since past that the list of freed blocks gives way to the free map. Runs
of free blocks go to the device in requests of up to 256 runs and 64 MB in all, which
a device taking several ranges a command (NVMe, ATA, virtio) discards in one; a
fragmented volume's first pass was otherwise a request per free run.

Each request waits until the volume has been quiet: no read, write or flush that
something waits for in flight for a quarter of a second
([`Reader::quiet`](../user-include/filesystem/format.h)). Another queue is not
enough, since a solid-state device may answer no read on any queue until a discard
finishes. On 2026-11-22, in a `sample -t 10 -c sample,sched,pager` capture of a
Chromium launch on the HP laptop's NVMe SSD, taken 39 s after boot while the first
pass ran, each 256-range request took about 2.1 ms. Reads on the faults' queue waited
a median of 1.99 ms for the device while one was outstanding, against 0.07 ms while
that queue was idle or reading a prefetch; that pass waited only for the volume's
executor to be idle, which it is whenever every caller waits on the device. While the
device works on a request, its blocks are marked used so nothing allocates and writes
them, and `committing_` is held so no commit writes the map with them marked.
An allocation that finds the volume full waits for the request rather than failing,
and the free space `statvfs` and `Stats.space` report counts its blocks as free, as
does the check that refuses a write growing a file by more than the volume has free (made
for growth of a megabyte or more). That check commits and looks again before refusing, since blocks freed since the last
commit are not counted free until one releases them; allocation commits for them the same way
when it runs short (`DesktopFormat::obtain`).

`Vfs.flush`, which `sync()` asks and which runs before the machine stops or sleeps
([power.md](power.md)), does not wait for quiet: after its commit, each volume
discards whatever has been freed at once (`settleDiscards`), with a pass already
under way going on without waiting, and commits again. A commit's checkpoint records
whether every block free when it started had been discarded (`kCheckpointDiscarded`
in [desktopfs.h](desktopfs/desktopfs.h)), and a mount from one that says so does not
discard every free block again. What that commit itself freed, the blocks of the
volume's own structures it replaced, is not discarded until it is freed again, and
neither is anything written after it into blocks a crash leaves free, at most what
the writeback timer had not yet committed. A pass over the whole volume is not
hurried: it stops, and the next mount starts it again.
A failed discard stops discards on that volume until it is mounted again.

`Stats.space` reports `discardedBlocks`, the blocks the device has been told about
since mount; the `discardsFreedBlocks` test watches it grow after a file is removed.
A volume that nothing writes after it is mounted runs no pass, since the writeback
timer starts with the first change. FAT discards nothing.

## Clones

A clone (`DesktopFormat::clone`, which `File.cloneFrom` reaches; see
[files.md](files.md#clones)) gives a file the block list of another, every pointer as it is, with
its birth, and marks every index changed, so the next commit writes the clone a tree of its own; its
data blocks are the source's. What the clone held is let go of first, as truncation lets it go.
A source with blocks no commit has published yet is committed first, so the two name each block
with the birth the commit that first published it gave it; one no commit publishes, an orphan, is
not cloned. It holds `committing_` throughout, so no commit is publishing either meanwhile.

**The shared-block table** counts what more than one file names: runs of blocks, each with how
many files beyond one name every block of it (`Shared` in [desktopfs.h](desktopfs/desktopfs.h)).
A block in no run has one owner. The volume holds it in memory whole (`shared_`), and every commit
after a change takes it as it was when the commit started and writes it whole, which is short
unless files have many runs; the checkpoint has `kFeatureShared` while it holds any, so a build
that does not know it refuses the volume rather than freeing a block another file uses. Freeing a
pointer looks its block up first (`DesktopFormat::give`): a block in a run loses one of its names
and stays, and any other is freed, or goes on a dead list, as before. Only file data is shared,
which is never mirrored, so the nodes of a tree and a directory's blocks are never looked up.

Births still decide whether a snapshot may hold a block, since a clone keeps them, and a block
reaches a dead list only once the last file naming it stops: **snapshots need no counts**. Nor
does a removed file's: an [orphan](#removed-open-files) is counted in the table as long as it is
open, and a block it shares stays marked used in the map and goes on the kept list, whatever its
birth; the mount after a stop takes the orphan out of what shares the block, and frees it if it was
the last, as removing it would have. The [intent log](#the-intent-log) records no clone: a file
given one is published by a commit, as is one given its tree by an exchange.

Revert counts what files share again from the snapshot's table, since a clone since may have named
its blocks, and so does [repair](#repairing), from the table it repairs, before it makes any holes.
A [conversion](#converting) writes a shared block again for each file that names it, so the files
no longer share it, which costs the space they saved. `tools/mkdesktopfs.py --check` counts the
files naming each data block, with the orphans the kept list names, against the table; `--update`
writes each file whole, so clones it rewrites no longer share.

## Snapshots

A snapshot keeps the volume as a checkpoint had it: a record in the snapshot table with a name,
any valid file name, the generation and object table of that checkpoint, when it was taken, a
random UUID of its own and who took it, and its dead list (below). A stream
[sent](#sending-and-receiving) from it names it by the UUID, and one received records the UUID of
the snapshot its stream started from.
`FileSystem.snapshot`, `snapshots`, `forget`, `openSnapshot` and `revert`
([filesystem.capnp](filesystem.capnp)) take, list, drop, mount and revert to them, and the
`snapshot` command does through the namespace ([The snapshot command](#the-snapshot-command)). A
snapshot is taken after everything written through the volume is written back and committed, and
is refused while the volume [converts](#converting) to another key, since it would keep blocks
under the key being left, or waits to revert.

A snapshot is a checkpoint, so it holds only blocks born no later than its
generation. When the volume stops using a block, it reuses it once the next commit is
written if the block was born after the newest snapshot, as with no snapshot held.
Otherwise a snapshot may hold the block, and it goes on the live volume's *dead
list*, which that commit extends. Births are on the volume, so this holds for blocks
written in earlier mounts too. See `DesktopFormat::give` in
[desktopformat.cpp](desktopfs/desktopformat.cpp).

Each snapshot has a dead list too. Taking a snapshot gives it the live volume's list,
which records what the volume stopped using since the snapshot before that the one
before may hold, and starts the volume on an empty one. So the list a snapshot or the
live volume owns holds blocks it does not reach, born no later than the snapshot
before it. Forgetting a snapshot walks the list of what follows it, the next snapshot
or the live volume: the blocks born after the snapshot before the forgotten one were
held by the forgotten one alone, and are freed by the commit that drops it; the rest
may be in the snapshot before, so they stay on that list, with the forgotten
snapshot's own list added. Forgetting therefore costs in proportion to what the
volume stopped using while the snapshot was held, not to the size of the volume.

**What each snapshot alone holds** is what forgetting it would free: the entries of the list that
follows it born after the snapshot before it, a mirrored pair counting as two blocks. Each record
keeps its count, and the newest's, which grows with every commit that adds to the live dead list,
is in the checkpoint (`Checkpoint::held` in [desktopfs.h](desktopfs/desktopfs.h)). Forgetting a
snapshot counts its neighbors again from the lists it reads, and a third, the list after the
snapshot that follows it, whose snapshot before is now another; taking one fixes the count of the
newest before it. A checkpoint records that its counts are current (`kCheckpointCounted`), and a
mount of one that does not, as a build that keeps no counts writes, counts every snapshot again
from the dead lists, and the next commit writes them.

A block's data is written before any commit names it, so its birth is zero until the
commit that first publishes it stamps it, in memory as that commit takes what it
publishes and in the node it writes. A block dropped before any commit named it has no
birth, and is freed as one born after every snapshot is, even when a snapshot is taken before the
next commit. The blocks a commit writes for
itself, its nodes and the volume's own structures, are born in the generation it
writes. A commit that fails is retried with the same generation, so what it stamped
stays true.

A dead list needs room to grow, and forgetting a snapshot writes the list it merges
before the two it replaces are freed. Every entry is a block in use, so together the
lists hold no more than one block of entries for every 256 in use. While a snapshot
is held, allocation for data keeps twice that free, counting blocks set aside as in use, and
removals and forgetting may use it, so neither fails on a full volume. A snapshot is refused if the volume does
not have that room when it is taken. See `DesktopFormat::deadSpace`.

A reachable block marked free is corruption, as is a block on a dead list that the
live volume still uses or that is on two lists. A block marked used that nothing
reaches or lists is wasted space, which a [repair](#repairing) reclaims; no path known
leaves one.
The host checker reports
blocks that only a kept root reaches, those that wait on a dead list with no kept root
reaching them, as above, and those that nothing accounts for, and checks each snapshot's count
against its lists. Retained snapshots
increase storage and write costs, so performance comparisons need equivalent volume
state.

`df` reports the free map's available blocks, less what is kept back for commits
and, with a snapshot held, for dead lists. It does not promise that the same number
of bytes can be written: a new file's trees need space, deferred frees wait for
commit, and snapshots can retain deleted contents.

### Mounting a snapshot

`FileSystem.openSnapshot` mounts a snapshot read-only as a source of its own, named as the volume's
with `@` and the snapshot's name after it, which the VFS mounts under `/Volumes` as
`LABEL (NAME)`, numbered after that if the name is taken (`Vfs.mountSnapshot`). It is a second
`DesktopFormat` (`DesktopFormat::openSnapshot`), with the live volume's superblock and keys and the
snapshot's object table, served by a `Volume` of its own over a second channel to the partition, so
it reads through a `Reader` of its own: nothing it reads changes while the snapshot is kept. It
allocates nothing and is never scrubbed apart from the live volume, whose scrub goes over every
snapshot. Its objects have the live volume's numbers, on a device of their own, and their births
tell a file from a later one that reused its number.

A mounted snapshot cannot be forgotten (`kBusy`), since its blocks would be freed under it: the
live format counts the formats reading each snapshot, which `Format::detached` lets go of when the
mount is withdrawn. `Vfs.forget` therefore withdraws a mount of the snapshot first, as a removed
volume's is, so files open on it fail with `kCanceled`; so does withdrawing the volume itself. The
mount table lists a mounted snapshot with its name and the volume it is a snapshot of
(`Mount.snapshot` and `snapshotOf` in [vfs.capnp](vfs/vfs.capnp)), with an identity of its own,
the volume's with `@` and the name, which never names the user volume. A snapshot of the user
volume is mounted without the key store, as `/User` is
([file views](files.md#file-views)).

### Reverting

`FileSystem.revert` has the live volume return to its newest snapshot when it is next mounted,
recorded in a commit of its own: the checkpoint names the snapshot (`Checkpoint::revert`), with
`kFeatureReverting`, which every commit carries until a mount reverts, and a build that does not
know refuses the volume rather than serving it unreverted. Only the newest: to go further back, the
snapshots in between are forgotten first, as ZFS's rollback requires, since a dead list assumes
one line of snapshots, each newer than the last. While a revert waits, no snapshot is taken and the
one it waits for is not forgotten; an empty name takes it back.

A mount that finds one reverts before it reads anything else from the volume
(`DesktopFormat::revertLive`):

- It frees every block born after the snapshot that the live volume uses: the object table's nodes
  and blocks born since, and in each table block born since, every object's tree from its root down,
  skipping each node born no later than the snapshot, which names nothing born later.
- It drops the live dead list and the kept list, whose blocks the snapshot holds and the volume now
  uses again, without moving their entries anywhere.
- The object table becomes the snapshot's, and the object map is made from it, which the next commit
  writes in place of the one the checkpoint names.
- The intent log is not replayed, since it recorded what the revert undoes; the commit frees its
  first block with the rest.

The first mount records it with a commit before serving anything (`DesktopFormat::verify`), so the
next does not revert again; on a device that cannot be written, every mount reverts in memory. A
volume the VFS can let go of is withdrawn as a removed disk's volume is and mounted again at once,
reverted (`Vfs.revert`), and files open on it fail with `kCanceled`. The user volume reverts when
the system next starts: nothing writes it then until the session does, and everything written to it
until then is lost.

### The snapshot command

`snapshot` ([snapshot.cpp](../apps/disks/snapshot.cpp)) names a volume by any path on it, as
`fsck` does:

```sh
snapshot list
snapshot take /User before-the-upgrade
snapshot mount /User before-the-upgrade
snapshot revert /User before-the-upgrade
snapshot send /User before-the-upgrade /Volumes/Backup
```

`list` prints each snapshot, when it was taken, whether it was received, what forgetting it would
free, where it is mounted, and whether the volume returns to it, and what a replica copies, for
every volume or the one named; `take`, `forget`, `mount`, `unmount`, and `revert`, with `--cancel`
to take a revert back, change them; `send` and `receive` copy them to other volumes
([Sending and receiving](#sending-and-receiving)). Listing needs only
the mount, as `Vfs.space` does. Everything else needs `vfs:snapshot`, which only the command and
the suite declare and a command line does not pass on, since forgetting and reverting lose what
a snapshot was kept for and a stream holds every file of a volume, so it is run from the
launcher's Run row ([bounded launches](../library/loader.md#bounded-launches)). The files `send`
writes and `receive` reads are opened by the command, with what the Run row gives it.

### Testing snapshots

`useSnapshots`, on the build's data volume through `FileSystem`, keeps the volume, writes with it
held, frees what was written since, forgets it, and with two snapshots checks that a file removed
while both held it is the newer's alone, which forgetting the newer frees whatever happens to the
older. It leaves `kept-across-boots`, which the next run finds read back from the volume.
`keepsSnapshots`, in `useFormatting` on `Format.disk`'s volume through the `snapshot` command,
mounts a snapshot and reads what the volume held when it was taken, with no file written after it
and no write taken; forgets it while it is mounted; and reverts the volume, which comes back
mounted again with what was written since gone and its space returned.

## Sending and receiving

A snapshot is copied to another desktopfs volume as a *stream*: everything it holds, or only what
changed since an older snapshot the other volume holds already, so a copy kept current costs what
changed rather than the volume ([send.cpp](desktopfs/send.cpp)). The volume receiving it becomes a
*replica* of the one sending, holding the snapshot as one of its own
([receive.cpp](desktopfs/receive.cpp)). ZFS's `zfs send -i` and Btrfs's `btrfs send -p` work the
same way. Backups built on this, which keep a replica current and thin its snapshots, are proposed
in [desktopfs-format-proposal.md](desktopfs-format-proposal.md#send-and-receive).

### Streams

A stream is records, each its kind and length and what the kind holds, laid out in
[stream.h](desktopfs/stream.h):

- **the start:** the UUID of the volume sending, the snapshot sent, with its UUID, generation, time
  and name, and the UUID of the snapshot the stream starts from, zeros for one of everything;
- **an object** that differs from what the snapshot it starts from has at its number, in order of
  number: its number, type, flags, mode, length, times and parent, followed by its blocks, each with
  its index, how it is stored (the flags of a [compressed chunk](#compression-and-sealing)'s first
  block) and its XXH3-128, and by runs of its blocks that are holes;
- **a removal** of a number the older snapshot has and the one sent does not;
- **the end:** how many records came before it, and a SHA-256 over them.

Nothing of the sending volume's own layout is in a stream: no block numbers, births or generations,
and every block is in the clear, whatever key it is stored under. Each object record says how the
object differs: it is **new**, which replaces whatever has the number, as one the older snapshot
lacks or one born again under a reused number is; its **contents** were all replaced, as an
[exchange](#exchanging-contents) or a [clone](#clones) since the older snapshot replaces them, which
its `grafted` generation says; or it **changed**, and only what changed follows. The first two are
sent whole; a stream of everything sends every object so, and the root's contents.

What changed is found without reading the rest. A node is never born earlier than what it names, so
a walk of the sent snapshot's object table and trees skips every node and block born no later than
the older snapshot: an object table block born no later is that snapshot's block too, holding the
same objects, and so is any node of a tree. An object changed since then (its `changed`
generation) sends the blocks born since, and the holes in each node written since, which may have
been blocks before. Each slot of a table block written since is compared with the older snapshot's
slot. So a stream costs reading what changed, not the volume.

`DesktopFormat::send` holds both snapshots while the stream exists, so forgetting either is `kBusy`
until it is closed, and reads through the volume's own reader, every block checked against its
pointer: a block that does not match ends the stream unfinished.

### Replicas

A replica keeps the sending volume's object numbers, so a directory's blocks arrive as they are and
name the same objects, and has its own placement, generations and births, written under its own key
if it has one. Its checkpoint records `kFeatureReplica` and the UUID of the volume whose stream it
last received (`Checkpoint::replicaOf`), and a mount serves it read-only. Its format still writes
for itself: receiving, forgetting snapshots, reverting, and the copies `fsck` repairs. It takes no
snapshot of its own (`kAccessDenied`), since the next stream starts from its newest.

A stream of everything goes to a volume holding nothing but its root, with no snapshots. Any other
goes to a replica whose newest snapshot has the UUID the stream starts from. A received snapshot is
named, dated and identified as the one sent (`kSnapshotReceived`, with the UUID its stream started
from in `Snapshot::source`), so a stream sent on from a replica, or back to the volume it copies,
starts from a snapshot the receiver knows by the same UUID. A stream whose snapshot the volume has,
by name or UUID, is refused (`kExists`).

Receiving takes the records as they arrive. A new object takes its number, past the end of the
table if it must, after whatever had it is freed; the others are loaded and given the header sent,
with what lies past a shorter length freed. Blocks go to blocks of the replica's own, a file's a run
of up to 64 at a time placed as writeback places a file, anything else's mirrored as metadata is,
and are checked against their XXH3-128 as they arrive. A commit every 8,192 blocks publishes what
came so far and lets go of the block lists of objects done with. The end's count and digest are
checked before the commit that takes the snapshot.

Each record says what an object is to be, not how to change it, so a stream applied again from its
start ends as applying it once does. A replica records the stream it is receiving, with the UUIDs of
the snapshots it starts from and ends in (`kCheckpointReceiving`), in a commit before it changes
anything, and the commit taking the snapshot clears it. Until then it takes no other stream
(`kBusy`): a stream cut short, damaged or stopped part way leaves a replica that receives the same
stream again, which finishes it, or [reverts](#reverting) to its newest snapshot, which undoes it
and the record. A replica part way through its first stream has no snapshot to revert to: the
stream is sent again, or the volume formatted again.

`FileSystem.send` serves a stream as a `Stream` that answers reads, and `FileSystem.receive` reads
one from a `Stream` it is given ([filesystem.capnp](filesystem.capnp)). `Vfs.send` and `Vfs.receive`
([vfs.capnp](vfs/vfs.capnp)) need `vfs:snapshot`, since a stream holds every file of a volume.
Once the format has taken a stream, every file and directory served from the volume before answers
`kCanceled`, as on a volume that went (`Volume::receive`), and the VFS withdraws the mount and mounts
it again once the stream ends, whole or not. It refuses the system and user volumes.

The `snapshot` command sends a snapshot into a volume mounted at a path, or to a new file, and
receives a file into a volume:

```sh
snapshot send /User today /Volumes/Backup
snapshot send /User today --from yesterday /Volumes/Stick/today.stream
snapshot receive /Volumes/Stick/today.stream /Volumes/Backup
```

Sending into a replica without `--from` starts from the sending volume's snapshot with the UUID of
the replica's newest, or sends everything to a replica with no snapshots.

What is not built:

- **Encrypted streams.** A stream is in the clear, so one in a file holds the files of an encrypted
  volume unencrypted. The proposal encrypts one written to a file under a key from the person's.
- **Sharing.** A stream carries no record of the blocks files [share](#clones), so a replica stores
  a shared block once for each file that names it.
- **Background scrubs of replicas,** which start after the writeback timer's commit, and nothing
  writes a replica. `fsck` scrubs one, and repairs its copies.
- **A writable replica.** Nothing turns a replica back into an ordinary volume; what it holds is
  copied out of it, or of its mounted snapshots, as from any volume. Nor is a replica's key
  changed once it is one: [converting](#converting) it is refused.
- **Moving streams directly.** A stream moves between processes 32 KB per `Stream.read`, through the
  `snapshot` command when it goes from one volume to another.

`desktopfs-crashpoints --send` ([crash points](../fuzzing.md#desktopfs-crash-points)) sends a
snapshot of a volume a random workload made, with a file three tree levels deep, a clone and an
exchange, to an empty volume, and then what changed by a second, and reads the replica whole each
time against the snapshot sent: every name and inode, mode, time, length and byte. It also stops the
second receive after each of its flushes and every seventh of its requests, and cuts its stream
short, and receives it again; and has a repair of each replica find nothing to do. `keepsReplicas`, in `useFormatting`, does the same
through the `snapshot` command between `Format.disk`'s two partitions: a stream of everything into
the replica, one of what changed through a file, a third into it from the newest snapshot the
command finds, comparing the trees each time; it also checks the replica refuses writes, a stream
it has, and one of everything.

## Removed open files

A file removed while something still has it is an orphan until nothing does; see
[Removing open files](files.md#removing-open-files) for when the library releases
one. Neither format records an orphan on the volume, so neither needs a pass at
mount to find them, and they differ in what a volume stopped with one keeps.

**Desktopfs.** An orphan is an object no directory record names. `orphan` loads its
block list, removes the record, and marks the object with no await in between, so a
commit takes either both or neither. The object then stays changed until released,
and every commit that takes it publishes its slot cleared and clears its data blocks,
its tree, and the blocks placed for its writeback, in the map it writes, as for an
object still being created; in memory they stay in use. The
exceptions are a block born no later than the newest snapshot, which the snapshot may
hold, and one another file [shares](#clones), which it holds: each stays marked, and goes on the
checkpoint's *kept list*, which each
commit writes afresh from the orphans open when it starts. A commit already writing
when the file became an orphan publishes it under its old name, as the directory it
writes still has the record. A volume stopped with an orphan therefore has no trace
of the object, and its blocks are free, except those the kept list names: the next mount gives
each back as removing the file would have, putting one a snapshot may hold on the live dead list,
where forgetting the snapshot frees it, and taking the orphan out of what shares a shared one, and
the commit after writes the list empty. `release` frees the
object as `remove` does. The suite's `useFormatting` withdraws its scratch volume
while a removed file a snapshot holds is open, and checks that forgetting the
snapshot afterward gives the space back. See
`DesktopFormat::orphan` in [desktopformat.cpp](desktopfs/desktopformat.cpp).

**FAT.** `orphan` deletes the records at once and keeps the cluster chain allocated,
with the file's first cluster, length and time in memory. Its inode is a number with
the top bit set, above every cluster, since a FAT inode is otherwise the first
cluster, which an empty file lacks and which changes when it gains one. A volume
stopped with an orphan leaves its clusters marked used and reached from nothing, as
an interrupted growth does (see [FAT](#fat)), and `fsck.fat` reclaims them. `release`
frees the chain. See `FatFormat::orphan` in [fatformat.cpp](fatfs/fatformat.cpp).

## File versions

`File.version` ([filesystem.capnp](filesystem.capnp)) answers a number that
changes whenever a file's bytes do and that no program can set, as
`Directory.setModified` sets a modification time to anything. Desktopfs answers the
generation its header records as the commit that last published a change to its
bytes: a write, a change of length, or the file being made. A change to the file's
time or mode leaves the number as it was. The library writes the file back first, and the
format commits when the file has a change no commit has published yet, so an answer
counts every store made before the call, at the cost of a commit for a file changed
since the last one. A store made while the call runs, into a page already granted
for writing, may be counted only by the next answer. The other formats answer zero. See `DesktopFormat::version` in
[desktopformat.cpp](desktopfs/desktopformat.cpp); the Policy service stamps
installed bundles with it ([changed applications](policy.md#changed-applications)).

## Compression and sealing

The host writer, with `--compress`, stores files a *chunk* at a time: sixteen blocks,
64 KB, aligned within the file, which is what a page fault reads. A chunk is
compressed with LZ4 only when that saves at least one block, and is then stored as the
length of the LZ4 block, four bytes, then the block, in as few blocks as hold them. The
chunk's first pointer names the first of those blocks and records in its flags the
algorithm and how many blocks there are; the pointers after it name the rest, and the
chunk's remaining pointers are holes. Every block keeps its own pointer and check, so
births, dead lists and discards treat compressed blocks like any other. Any other
chunk is stored as it is. A file with a compressed chunk has the compressed flag in its
header, and `Format::fetch` reads it a chunk at a time and decompresses what the pager
asks for; a file with none is stored as any other. Guest writes do not compress files,
and compressed files are read-only.

[tools/lz4.py](../tools/lz4.py) and the guest decoder must agree independently of the
volume checks: valid checks on compressed bytes cannot prove that a decoder
produces the intended file. Integration tests therefore read compressed content
through the running filesystem, and the host checker reads it back with
`tools/lz4.py`, as `--read` does.

A sealed volume is read-only at the format level, and its pointers check their blocks
with SHA-256, the first sixteen bytes of the digest, rather than XXH3, so the volume's
tree is a hash tree. Its *seal* is a SHA-256 over the superblock, with its check and
seal fields read as zero, and the one checkpoint, whose tree every block of the volume
hangs from. Probing a sealed volume reads the seal it claims; the first mount checks
it against the superblock and checkpoint it read, two blocks, and fails with
`kBadFormat` if they do not match (`Format::verify` in
[format.h](../user-include/filesystem/format.h)). From then on every read, page fills
included, checks its block against the SHA-256 in the pointer naming it, so a block
changed on the device at any time fails when it is read rather than reaching a
program. The superblock records which check the volume's pointers use, and a mount
refuses a sealed volume that does not use SHA-256 or a writable one that does.

Since nothing will ever use a sealed volume's free space, the writer sizes it to the
blocks it uses unless `--size` says otherwise. A partition holding one may be larger:
the volume's extent is the block count in its superblock, which a mount requires the
partition to hold.

The seal detects changes relative to its stored digest. It is not authenticated:
an attacker who can replace the image can also replace the digest. There is no
trusted signing key or verified-boot chain in this implementation.

## Encryption

A desktopfs volume made by `mkdesktopfs --encrypt` ([Formatting a
partition](#formatting-a-partition)), or by the host writer's `--encrypt`, is encrypted from the
start, and a mounted one is encrypted, decrypted or given a new key in place, in the background
([Converting](#converting)). An encrypted user volume is unlocked at boot by the lock screen
([lock.md](lock.md#unlocking-at-boot)). [encryption-proposal.md](encryption-proposal.md) plans what
follows, and why the design is what it is.

Every block is encrypted but the superblock, the [key area](#the-key-area) and the first 32 bytes of
each checkpoint, which hold its generation, the key generation of the rest and its check: so a
mount chooses the newest checkpoint before decrypting anything, and the namespace can name the
volume while it is locked. The cipher is AES-256-XTS (IEEE 1619) on the processor's AES
instructions, each 4096-byte block a data unit and its number in the volume the tweak
([cipher.cpp](desktopfs/cipher.cpp)); a processor without them refuses to encrypt or unlock. The
known answers in [cipher_vectors.h](desktopfs/cipher_vectors.h), IEEE 1619's and OpenSSL's, are
checked on the build machine (`desktopfs cipher`) and by `useCipher` on each architecture the suite
runs on.

Each pointer records the key generation its block is under, and its check is of the plaintext, so
every read decrypts and then checks, as it would read a block in the clear. A checkpoint is
encrypted as a whole block, its first 32 bytes then put back in the clear, which XTS allows since
it encrypts each 16 bytes apart under a tweak of their place, and its check covers it as stored. A
volume encrypted when it is made is under generation 1 (`kFirstKey` in
[desktopfs.h](desktopfs/desktopfs.h)); a volume is under two generations at once only while it
[converts](#converting) from one to the other.

### Locked volumes

Probing a volume whose newest checkpoint is under a key answers `locked`
([filesystem.capnp](filesystem.capnp)), having read only the superblock and the checkpoints. The
VFS lists it at its mount point with `Mount.locked` set, opens nothing there (`kAccessDenied`), and
reports no space; `FileSystem.mount` fails with `kNotReady`, and a flush passes over it.
`Vfs.unlock` gives it the key of a generation, which the file system service passes to the format
(`Format::unlock`); `Vfs.keyArea` and `Vfs.setKeyArea` read and replace its key area, locked or
not. All three need the `vfs:unlock` scope, which `lock`, `mkdesktopfs`,
[Setup](../apps/setup/README.md) and the suite declare, so the first two are run from the launcher's
Run row ([bounded launches](../library/loader.md#bounded-launches)).

Given the key its checkpoint is under, DesktopFs decrypts the checkpoint, then reads everything a
probe of a volume in the clear reads, the intent log's replay included, each block checked against
its pointer: a wrong key gives a checkpoint that does not parse or pointers that match nothing, and
the volume stays locked. Keys of other generations are taken without a check, and are given first.
The volume is locked again whenever it is next attached. While it is unlocked, its key is in
DesktopFs's memory, expanded into AES round keys, and nowhere else.

### Where it is encrypted

In DesktopFs's process, as blocks pass between it and the block driver
([desktopformat.cpp](desktopfs/desktopformat.cpp)):

- The format's own reads, of nodes, tables, maps, directories, the intent log and compressed
  chunks, decrypt the block read under its pointer's key, then check it. Its writes encrypt a copy
  under the volume's current generation as they go to the device, and the pointer records the
  generation the write took, so one under way when a conversion starts is recorded under the
  generation it went to the device under. The intent log is under its checkpoint's generation.
- A page fill decrypts the buffer the driver lent in place, before it is checked and its pages go
  to the file (`Format::checkRead`). Each run of a fill is under one key, which `Format::extent`
  reports with where the run is (`Extent::key`) and the Volume passes on in the run's
  `Reader::Segment`, so a fill decrypts correctly even when the file changes while it reads.
- Writeback collects dirty pages into a lent buffer and asks `Format::place` where each run goes,
  which answers the generation it is under (`Extent::key`). A run under a key goes to
  `Format::sending`, which encrypts it in place under that generation; the Volume keeps a plaintext
  copy of what it collected, for `Format::wrote` to check and record under the same generation, and
  for a write that has to be retried. It makes the copy before collecting when the volume is
  encrypted (`Format::encrypts`), and otherwise at the first run placed under a key.

The [Reader](../library/filesystem/reader.cpp)'s cache of small reads holds what the device holds,
ciphertext. Discards are sent as for a volume in the clear, so the device and anyone who later reads
it can tell which blocks are free.

### Converting

A mounted volume is converted to another key generation in place: encrypted from the clear,
decrypted to it, or given a new key, as after a password or recovery key may have leaked. What it
holds is written again through the format's own copy-on-write, a piece at a time, in the background,
while it is used ([convert.cpp](desktopfs/convert.cpp)).

`Vfs.convert`, which needs `vfs:unlock`, gives a volume the key of a new generation, or generation
zero for the clear, through `FileSystem.convert` and `Format::convert`. The key area must hold the
new key first: from then on, the volume is under it. `Format::convert` takes `naming_` and
`committing_`, so no directory change, commit or intent log record is part way through, switches the
generation everything is written under, and commits at once. Every checkpoint from then until the
conversion finishes records `kFeatureConverting`, the generation converted from and the one converted
to, and how far it has got, past the clear part, so a mount goes on with it, and a build that does
not know the feature refuses the volume. A checkpoint is under the generation converted to, or while
converting to the clear, the one converted from, so a volume any part of which is encrypted is
locked when it is probed. Unlocking it then needs both keys, which `lock unlock` gives, oldest
first; a mount missing either says which. A volume holding a snapshot is not converted, since the
snapshot would keep blocks under the key the conversion leaves, and none is taken while one goes
on.

Writeback under way when the generation changes goes to the device under the old one, recorded so
(see [Where it is encrypted](#where-it-is-encrypted)). So the Volume writes every file back, each
under its lock, which waits that writeback out, before it asks the format to go on
(`Format::convertPass`); after that nothing is written under the old generation, and a mount
part way through has nothing under way to wait for.

The pass goes over the objects in order of number, as long as the volume is
[quiet](#discarding-free-blocks), a piece of about 1,024 blocks or objects at a time, holding
`naming_` and `committing_`. It loads an object's block list, writes each data block under another
generation again into a new block, placed as writeback places a file's, and puts it in place of the
old one if that is still there: a file written meanwhile has its own new block there already. A
block that does not match its pointer, nor its copy, is written again as it reads, so it stays
damaged rather than holding the conversion up; one the device cannot read stops it. Each node
under another generation has the first data block under it marked changed, so the commit that
publishes the object writes the node again. Neither changes the object's
[version](#file-versions) or its times. A block list the pass loaded is let go of once a commit has
published it and nothing uses it (`Object::busy`), so a conversion leaves no more of them in memory
than writing files does. Compressed chunks are written again as stored, and orphans, which no
checkpoint names, are passed over.

The pass commits every four pieces, 16 MB, which records how far it has got and frees what it
replaced. When every object is done, the commit that finishes it writes again what of the object
table, object map, free map, snapshot table and dead and kept lists is still under another
generation, records no conversion, and has every free block [discarded](#discarding-free-blocks),
since those hold what the volume held under the old key or in the clear. A device that does not
discard keeps that in its free blocks, as an SSD keeps it in flash the drive has not erased. A pass
that stops, for want of free space, say, which a conversion needs a piece's worth of, is asked
again a minute later at the soonest, and goes on at the next mount in any case.

`Vfs.encryption`, of a mount the caller can see, answers the generation a volume is under and, while
it converts, the one it converts from, the objects gone over and how many it has, and why a pass
stopped.

### The key area

The key area is four blocks in each [root area](#desktopfs-layout), at the start and, reversed, at
the end. Each copy begins with `DTOPKEYS`, a generation, the payload's length and its SHA-256, and
the payload follows from byte 64, up to 16,320 bytes (`readKeyArea` in
[desktopfs.cpp](desktopfs/desktopfs.cpp)). A read takes the newest copy whose digest matches; a
change writes the start's copy one generation past the newest, flushes, then writes the end's and
flushes, so either copy survives a bad sector or a stop part way.

What the payload says is the slots' ([slots.cpp](lock/slots.cpp)): a version, then records, each a
kind, a length and its bytes, every wrapped key under AES-256-GCM with the record's other fields as
associated data, so a wrong secret or a changed record fails to unwrap rather than giving a wrong
key.

- **The password slot** wraps a random 256-bit *wrapping key* under HKDF-SHA256 of the password
  stretched by Argon2id, with the salt and Argon2id's memory, passes and lanes beside it:
  256 MB, three passes and four lanes, run on one thread. They are checked against bounds when
  read, up to 1 GB, 16 passes and 16 lanes, since whoever holds a disk can write its key area.
- **A password slot sealed to a TPM**, which the Lock service keeps in its place on a machine with
  one, also holds what the TPM sealed, a random 256-bit secret under an auth value derived from the
  stretched password, and wraps the key under HKDF-SHA256 of the stretched password salted with that
  secret, so only that machine's TPM and the password together open it
  ([lock.md](lock.md#the-tpm)). What the TPM sealed is checked against a bound of 1,024 bytes when
  read.
- **The recovery slot** wraps the same key under HKDF-SHA256 of a random 128-bit recovery key and
  a salt. The recovery key is printed once, as eight groups of four hexadecimal digits, and read in
  any case with any dashes and spaces.
- **A volume slot** for each key generation wraps the volume's 512-bit XTS key under HKDF-SHA256 of
  the wrapping key and a salt of its own.

On the user volume the key area holds the person's record whether or not the volume is
encrypted: the password and recovery slots, whose wrapping key is the person's key, and a volume
slot only if it is encrypted. The [Lock service](lock.md#the-persons-record) reads and writes it.

The `lock` command ([lock.cpp](../apps/lock/lock.cpp)) reads a volume's password, or with
`--recovery` its recovery key, from standard input, with echo off at a terminal, and opens the slot.
A password slot sealed to a TPM it refuses for the recovery key, since only the Lock service reaches
the TPM, as do `tools/mkdesktopfs.py` and the other host tools:

- **`lock unlock VOLUME`** gives the volume each key it unwraps, oldest generation first.
- **`lock encrypt VOLUME`** adds a volume slot for a new generation, past every one the area has a
  slot for, wrapping a new random key, and [converts](#converting) the volume to it. A volume with
  no password slot gets a new password, read twice at a terminal, and recovery key, which it prints,
  as `mkdesktopfs --encrypt` does; the user volume's password is the person's, which `lock password`
  sets first.
- **`lock rekey VOLUME`** does the same for an encrypted volume, and **`lock decrypt VOLUME`**
  converts it to the clear.
- **`lock status [VOLUME]`** says whether each volume, or one, is locked, encrypted or in the clear,
  how far a conversion has got, and whether its password is sealed to the machine's TPM.

Each answers once a conversion has started. The [Lock service](lock.md#encrypting-the-user-volume)
converts the user volume on the trusted path instead, for the Settings window's Encryption page. A
volume slot of a generation below the lowest the volume is under is of no use to it, and `lock
unlock`, `lock status` and each conversion drop such slots from the area, as the Lock service does
once a conversion of the user volume finishes; that needs no secret, since a slot's generation is in
the clear. So the key a
volume was given a new key in place of goes once that conversion has finished. A decrypted volume
keeps the slot of the key it had, which opens nothing on it: with the volume in the clear, `lock`
cannot tell that slot from one a conversion about to start has just added.

### On the build machine

`tools/mkdesktopfs.py --encrypt --password-file FILE` makes an encrypted volume under the password
on FILE's first line, and prints its recovery key. `--check`, `--list`, `--read` and `--update`
read one given `--password-file` or `--recovery-file`; `--update` writes it again under the same
key, with its key area as it was. They reach OpenSSL's libcrypto through ctypes
([crypto.py](../tools/crypto.py), [keyslots.py](../tools/keyslots.py)): Homebrew's on a Mac, the
system's on Linux, or the one `DESKTOP_LIBCRYPTO` names. A volume in the clear needs none.

[emptyvolume_test.py](../tools/emptyvolume_test.py) checks that `EmptyVolume` encrypted under a
known key is byte for byte what the host writer makes under it, and
[mkdesktopfs_test.py](../tools/mkdesktopfs_test.py) checks the command line: both secrets, a wrong
one, a damaged copy of the key area, and an update.

### Testing and measuring

`formatsEncrypted` in [testsuite.cpp](../apps/testsuite/testsuite.cpp), part of
`useFormatting`, formats `Format.disk` with `--encrypt`, writes a file that only the intent log
makes durable and a larger one truncated part way into a block, and then three times withdraws
the volume without a flush, checks it comes back locked and refuses a wrong password, and unlocks
it: with the password, with the recovery key, and with the start's copy of the key area
overwritten, reading both files back each time. It leaves the volume locked for the end of the
run.

`convertsEncryption`, also in `useFormatting`, writes several pieces' worth of files to the volume in
the clear and runs `lock encrypt`, `lock rekey` and `lock decrypt` in turn, each while it writes a
file and over part of another with `fsync`. Once `lock status` says a conversion has gone over some
objects and not all, it syncs, which records how far it has got, and withdraws the volume without a
flush; the volume comes back locked, unlocks with the password and every file reads back, and it
goes on from where the sync left it and finishes, after which they read back again. The rekey drops
the first key's slot, and the volume decrypted comes back in the clear.

`tools/run.py test aarch64 --headless --command-line measure=crypto --tests measureCrypto` times
the cipher on one thread over buffers of a block, 64 KB and 1 MB.

## FAT

[fatformat.cpp](fatfs/fatformat.cpp) reads and writes FAT32 volumes, and
[fat.cpp](fatfs/fat.cpp) decodes their structures. A file's inode is its first
cluster. Operations that change the volume run one at a time behind a lock in the
format, since each reads the allocation table or a directory, decides, and writes,
and two interleaved would take the same free cluster or the same free records.
Reads, including locating a file's bytes for writeback, do not take it.

Short (8.3) names are the one legacy code page on a volume. Read, their bytes above 0x7f are
decoded from code page 437, so every name reaches callers as UTF-8. Written, a short name is
ASCII only: a name with any other character goes in long-name records, with an ASCII short name
generated beside it.

A name's records are one run: the first run of free records long enough, or else the free space
at the directory's end, its end-of-directory marker and any free records just before it, with as
many cleared clusters added after it as the rest of the run needs. A directory has no length but
its chain. The run starts at that marker rather than in the first added cluster, since a marker
left before it would end the directory there and hide the name, and a long name may take more
than one cluster of 512-byte clusters' sixteen records. `growsFatDirectories` in
[testsuite.cpp](../apps/testsuite/testsuite.cpp) fills a directory across clusters on the boot
disk's FAT volume.

Growing a file, whether by `setSize` or by `File.allocate`, takes every cluster it
needs in one pass:

1. The free-cluster count is checked first, so a growth the volume cannot hold fails
   having written nothing. It is counted from the table on a mount's first
   allocation or `statvfs`, and maintained after that.
2. The search starts at the FSInfo next-free hint and chains the free clusters it
   finds to one another, in memory.
3. The new clusters are cleared, one request per run of consecutive clusters.
4. The changed table blocks are written to every FAT copy, consecutive blocks in one
   request, and the block holding the link from the file's old last cluster after
   all the others.
5. The directory record takes the new first cluster, length and time. A record
   edit that changes nothing is not written, as when a write inside the file's
   length lands within the same two seconds, FAT's timestamp resolution, as the
   last.

Freeing a chain also changes the table in memory and writes each changed block
once. The FSInfo hints are written by `commit`, at the library's flush points,
rather than with each change.

The writes are sent in the order above, but nothing waits on a flush barrier
between them, so a device with a volatile write cache may store them in another
order. In the order they are sent, a crash leaves:

| Interrupted | Left on the volume |
|---|---|
| Growing, before the link is written (for a file that had no clusters, the record) | Clusters marked used that no file reaches; a checker such as `fsck.fat` reclaims them |
| Growing, after the link and before the record | A chain longer than the file's recorded length |
| Shrinking, while freeing what is past the new end | Clusters marked used that no file reaches |
| Before the hints are written | A stale free count and search start, which are advisory; this service counts from the table |
| While a removed file is still open (an orphan) | Its clusters marked used that no file reaches |
| Renaming or moving, after the new records and before the old are deleted | Two names for one file or directory, which a checker reports as cross-linked |
| Moving a directory, before its `..` record names its new parent | A directory whose `..` leads to the one it left; a checker repairs it |
| Renaming over an existing name, after the library removed it and before the new records | The replaced name gone and the renamed file still under its old name: FAT cannot replace in one step, so the library removes the destination first |

Removing a file, and truncating one to nothing, rewrites its record before freeing
its chain, so in the order sent no record names free clusters.

### FAT write throughput

`tools/run.py test x86_64 --headless --command-line measure=fatwrites` writes new
files to the boot disk's FAT volume (`BOOT`, 512-byte clusters), syncs and removes
them, and logs each; see `measureFatWrites` in
[testsuite.cpp](../apps/testsuite/testsuite.cpp). On 2026-10-07, with QEMU's
interpreter (TCG) on an Apple M1 Pro:

| Written as | Writing | Syncing | Removing | Overall |
|---|---:|---:|---:|---:|
| 4 MB in 4 KB writes | 4.1 s | 0.03 s | 0.07 s | 1.0 MB/s |
| 4 MB in 64 KB writes | 0.41 s | 0.03 s | 0.06 s | 9.3 MB/s |
| 1 MB in one write | 0.04 s | 0.01 s | 0.02 s | 21 MB/s |
| 8 MB in one write | 0.24 s | 0.10 s | 0.13 s | 24 MB/s |

Writes of 4 KB, which toybox's `cp` makes, are bound by each write's
`File.allocate` round trip and the directory and table reads it makes.

## Metadata and images

Desktopfs stores file type, permission bits and timestamps, but no ownership, since every
file belongs to the one user ([permissions](files.md#permissions)). An object's mode is
a field of its header, 07777 as `st_mode` holds it below the type. Times are recorded in
nanoseconds and reported in seconds. Symlink targets are object contents, one block,
made by `Directory.createLink` or by the host writer, which creates the links used for
Toybox command names; see [files.md](files.md#symbolic-links). Hard links, quotas,
extended attributes and atime are unsupported.

| Image | Partition | Use |
|---|---|---|
| `Boot.disk` | FAT32 | Kernel, boot archive and the EFI loader |
| `Desktop.img` | desktopfs | Sealed, read-only `/Desktop` install |
| `Data.img` | desktopfs | Writable data and home directory |

`Boot.disk` carries a GUID partition table with one EFI system partition,
which is what a machine's firmware boots, and which only the system writes, as every
[boot partition](files.md#boot-partitions); every other image has a master boot record.
`services/volumes` reads both. QEMU virt receives its kernel and archive directly rather
than off a disk, unless it is run [through firmware](../kernel/boot.md#the-arm-machines). [tools/mkdiskimage.py](../tools/mkdiskimage.py) puts the EFI
system partition and both volumes on one GPT disk, `Desktop.usb`, for a PC booting
from a single stick; it gives the sealed system volume a partition larger than
itself, so [tools/deploy.py](../tools/deploy.py) can write a later build's into it.
A virtual machine is given two disks made the same way, so that a later release can
replace its system and keep its data: `System.disk`, holding the boot partition and
the system volume's slot, and `User.disk`, holding the data volume alone, in a GUID
partition table with no boot partition. The stick's data volume and the user disk's
take the rest of a larger disk at [its first boot](#a-first-boot). See
[kernel/boot.md](../kernel/boot.md).

## Partitioning a disk

`partition` changes what partitions a disk has, as [Setup](../apps/setup/README.md) does in a
window:

```sh
partition list
partition table block/1
partition create block/1 --size 512M --type efi --name EFI
partition create block/1 --name Data
partition prepare block/1 --user alex
partition rename volume/5 Archive
partition label volume/5 Archive
partition grow volume/5
partition delete volume/4
```

`list` shows each disk, its partitions in the order of their blocks and the free space between them.
`table` gives a disk a new GUID partition table, which a disk with a master boot record or none
needs before anything else. `create` makes an empty partition in the first free space with room for
it, or with no `--size` in all of the largest. `--type` says what it is for, as its
[type](#partition-types) in the table: `desktop`, for a desktopfs volume, `system`, a [system
slot](../kernel/boot.md#installing-to-a-disk), `fat` or `efi`.
`prepare` makes what an install needs ([below](#preparing-a-disk)).
`grow` makes a partition longer, into the free space after it, and a desktopfs volume in it
[fills it](#growing) when it is next mounted. `partition --help` lists the options.

A partition's name is in the disk's table, and the label of the volume in it is the volume's own:
`rename` changes the one, and `label` [the other](#changing-a-label).

Nothing is moved or made shorter. The partitions holding the running system and `/User` are never
deleted, and one that holds anything `mkdesktopfs` would
[ask about](#formatting-a-partition) is deleted only with `--force`. So is what a disk with no
partitions holds, which may be a file system in the whole of it: `table` needs `--force` unless the
disk is blank, has a GUID partition table, or has a master boot record and starts with no signature
`mkdesktopfs` recognizes. It is run from the launcher's Run row, as `mkdesktopfs` is.

[partition.cpp](../library/setup/partition.cpp) in the
[setup library](../library/setup/README.md) works out the layout, and
[partition.cpp](../apps/disks/partition.cpp) is the program over it. Volumes writes the table, for
the library holds no disk, only partitions: `VolumeRegistry.layOut` takes every partition the disk
is to have, and is answered only for a program given `volumes:partition`
([volume.capnp](volumes/volume.capnp)). The caller says which table it read, so a layout worked out
from one that has since changed is refused. Volumes:

1. Reads the table again and checks the whole layout (`layOut` in
   [guidtable.cpp](volumes/guidtable.cpp)). A partition the disk has is known by its unique GUID,
   and keeps its place in the array, which is the number Linux knows it by.
2. Stops serving the partitions that go: their channels fail and their mounts are withdrawn, as for
   a [claim](#block-cache-and-removable-media), so nothing writes to blocks another is given. One
   that is claimed is refused instead.
3. Clears the first and last megabyte of each new partition, where what identifies a file system is
   kept, so that a volume whose blocks it was given is not found in it.
4. Writes the backup table at the disk's end and flushes, then the primary and the protective MBR,
   and flushes. A stop between the two leaves a primary that checks, or a backup the next boot makes
   it again from.

A partition that stays is not withdrawn: its channels keep the length it had when they were opened,
and its volume stays mounted.

[guidtable_test.py](../tools/guidtable_test.py) checks the table rules on the build machine against
[tools/gpt.py](../tools/gpt.py), and the suite's `usePartitioning` runs the command on a disk
`tools/run.py` attaches to a test machine, `Whole.disk`, which it also prepares.

### Partition types

A partition's type in a GUID partition table says what it is for. DesktopOS has two of its own
([partition_types.h](../common-include/desktop/partition_types.h)), which other systems leave alone,
Windows without offering to format them:

| Type | What it is |
| --- | --- |
| `5a9fa894-b111-413e-a052-d2592dcaf516` | a system slot |
| `c7310633-82f0-489a-88a6-26c6c7c11655` | any other desktopfs volume, such as a user volume |

`partition` and Setup make partitions of these types, of Microsoft's for a FAT volume, and of the EFI
system partition's. What a volume is, though, the system reads from the volume, whatever the type of
its partition. The type counts in two places:

- An empty partition is a system slot by its type, or by the name `Desktop System`, which tools that
  know nothing of the type can give one.
- The driver of [a Mac's SSD](../drivers/README.md#an-apple-processors-ssd) writes only to partitions
  of these two types and to the EFI system partition.

### A Mac's disk

An Apple silicon Mac starts from partitions of its own SSD, and can need another Mac to restore it
once they are damaged. So the system never changes an Apple partition, nor the table of a disk that
has one. A partition is Apple's by its type, whose GUID ends `-11aa-aa11-00306543ecac` as all
of Apple's do (`isAppleType` in [guidtable.cpp](volumes/guidtable.cpp)).

Volumes keeps to this for every program, since none reaches a disk but through it:

- An Apple partition is read only. A write to one is refused with `kAccessDenied`, here and in the
  driver, whose [window](#block-cache-and-removable-media) onto it is read only too, and so is a
  claim, which is how a partition is formatted.
- `VolumeRegistry.layOut` refuses the disk with `kAccessDenied`, whatever the change and whichever
  partition it is to.
- What Volumes does to a table unasked it leaves out: a primary table that does not check is read
  from its backup and not mended, and a [first boot](#a-first-boot) does not take the rest of the
  disk.

Partitions of other types on such a disk are read and written as anywhere else. The SSD inside a Mac
is stricter: only [DesktopOS's types](#partition-types) and the EFI system partition are written.
macOS makes and deletes partitions, and `partition` and Setup say so in place of offering a change.
Its `diskutil addPartition` takes a type's GUID between percent signs as the format, which is how a
Mac is given system slots and a user volume. An install goes into them as into any others. At the end
of a larger partition `diskutil` puts an `Apple_Boot` partition of 134 MB, as it did for 2 GB and not
for 1 GB, which is Apple's by its type and so is left alone.

The suite's `useMacDisk` tries each change on `Mac.disk`, a disk laid out like a Mac's whose primary
table is damaged, and `tools/run.py` then checks that nothing outside the one partition the test
formats is different.

## Preparing a disk

An [install](../kernel/boot.md#installing-to-a-disk) needs an EFI system partition and a system slot,
two to keep one build while the next is written, and the installed system a
[user volume](#a-persistent-user-volume). `partition prepare` and [Setup](../apps/setup/README.md)
make those a disk does not have, in its free space, and change nothing that is there
([prepare.cpp](../library/setup/prepare.cpp)): an EFI system partition of 512 MB, formatted as FAT32;
enough slots of 4 GB to make two, left empty, or one where there is no room for another; and, unless
the disk has a volume that is marked as a user volume or is `/User`, one in all of the largest space
left, if that is 1 GB at least, labeled with a [user name](#the-user-name): the one Setup asks for,
or `partition prepare --user` names, `User` without it. All are made in one change to the table,
then formatted.

A disk without a GUID partition table is given one first, with `partition table`, or by Setup when it
erases the disk.

## Boot entries

A PC's firmware keeps what it can start as *boot entries*, each a description and, for an
installed system, the EFI program to start and the partition that is on, and the order it tries them
in. `VolumeRegistry.bootEntries` lists them in that order, and `addBootEntry` puts one first for a
program on a partition, unless an entry starts it already, which is left where it is: someone may
have chosen the order ([volume.capnp](volumes/volume.capnp)). Both are only for a program given
`volumes:boot`, which `sysinstall` and [Setup](../apps/setup/README.md) have. They are Volumes's to
offer because an entry names a partition by the GUID, the number and the blocks its table gives it.

An entry is the variable `Boot####`, an EFI_LOAD_OPTION, and the order is `BootOrder`; the kernel
[reads and writes](../kernel/boot.md#runtime-services) both for Volumes, and no other variable.
[bootentry.cpp](volumes/bootentry.cpp) adds an entry under the first number that is free, or that of
one for the same program that the order leaves out, and writes it before the order that names it, so
a stop between the two changes nothing the firmware does. Programs are told apart without regard to
case or a first backslash, as firmware and other systems' tools differ in both. Its host test is the
`boot entries` test, and `tools/run.py --install`
[boots through](../kernel/boot.md#installing-to-a-disk) an entry.

Firmware can be slow to write a variable, and may put the entries in another order by its own
settings. The virt board has no firmware that keeps any, so both calls return `kNoCall` there.

## Formatting a partition

`mkdesktopfs` formats a partition as an empty desktopfs volume from the running
system, as `tools/mkdesktopfs.py --output` does from another, and `mkfat` as an
empty [FAT32](#making-a-fat-volume) one. [Setup](../apps/setup/README.md) does both in a window:

```sh
mkdesktopfs --list
mkdesktopfs --label Data volume/5
mkfat --label CAMERA volume/6
```

The partition is named as `--list` shows it, such as `volume/5`, by a GPT
partition's unique GUID, or by the mount point of the volume it holds. `--label`
names the mount point, and is at most 64 bytes of UTF-8; with none the volume is
mounted as `Untitled`. `--uuid` gives the volume's identity, which `user=` names,
and by default it is a new random one, printed as `desktopfs:…`. `--user` marks it
as a user volume, which may be mounted at `/User` without `user=` naming it (see
[The system and user volumes](#the-system-and-user-volumes)). `--encrypt`
[encrypts](#encryption) it under a new key, wrapped under a password read from
standard input, asked twice at a terminal, and under a recovery key it prints, then
unlocks it. `--dry-run` says what would be formatted and writes nothing. `mkdesktopfs --help` lists the options.
The partition table is not changed, so the partition keeps its type and name. `mkfat` takes
`--label`, `--force` and `--dry-run`. The
[setup library](../library/setup/README.md) does the work
([format.cpp](../library/setup/format.cpp)), and
[mkdesktopfs.cpp](../apps/disks/mkdesktopfs.cpp) and [mkfat.cpp](../apps/disks/mkfat.cpp) are the
programs over it. What follows is true of both, but for the layout, which is desktopfs's.

Each writes the partition through the partition layer (`volumes`), which only the system grants, so it
is run from the launcher's Run row, which opens it as itself with its output in a Terminal; started
from a shell, it is refused the partition layer, as any program a command line starts is
([bounded launches](../library/loader.md#bounded-launches)).

It refuses the running system volume, and, without `--force`, a partition that:

- holds a mounted volume, `/User`'s included;
- is an EFI system, BIOS boot or Microsoft reserved partition;
- or begins with the signature of a file system another system uses, such as
  ext4, Btrfs, XFS, Linux swap, LUKS, NTFS or APFS (`kSignatures` in [format.cpp](../library/setup/format.cpp)),
  or a FAT or desktopfs volume nothing mounted.

Recognizing signatures is a guard against naming the wrong partition on a disk
shared with another system, not proof that a partition is empty: one holding
something it does not recognize is formatted without asking. `--list` shows what
it recognizes on each partition nothing has mounted.

The volume is `EmptyVolume` in [desktopfs.h](desktopfs/desktopfs.h): what
`tools/mkdesktopfs.py` writes for a volume with no entries, which
[emptyvolume_test.py](../tools/emptyvolume_test.py) checks byte for byte on the
build machine, and checks with that tool's reader. It is both root areas, the root
directory's block, the free map and its tree, the object map and the object table, with a
[copy](#mirrored-metadata) of each of those past the root area: twenty-six blocks for a 64 MB
volume, and for a larger one, 64 KB more of map and its copy for every gigabyte; encrypted,
every one of them is, and the key area holds its slots. Slots the
first checkpoint does not use, and the key area of a volume in the clear, are written as
zeros, since a stale checkpoint with a higher generation would be the one a mount
chose. Nothing between those blocks is written: the map marks it free, and nothing
reads a free block.

Formatting claims the partition through `VolumeRegistry.claim`, which withdraws
any mount of it, then:

1. Discards the whole partition, on a device that
   [discards](../drivers/README.md#discarding-blocks), so an SSD stops keeping what
   it held.
2. Writes every block of the volume but its two superblocks, and flushes.
3. Writes the superblocks, and flushes, so a superblock naming the new volume is
   on the device only once what it describes is. An interrupted format leaves
   nothing a mount accepts, or, over a desktopfs volume of the same size whose
   block 0 was not discarded, the new empty volume under the old one's label and
   identity. Pointer checks refuse a checkpoint whose blocks were not all
   written.
4. Closes the claim, waits for the VFS to mount the partition, and checks the
   mount's identity is the one written.

`useFormatting` in [testsuite.cpp](../apps/testsuite/testsuite.cpp) formats the
partitions of `Format.disk`, a blank disk `tools/run.py` attaches to a test run's
machine beside its data volume and names to the suite as `formattest=` and, for a
[replica](#sending-and-receiving), `replicatest=`, with their unique GUIDs. The
suite formats no other, and a run without them, such as a network boot, skips the
test.

### Making a FAT volume

The volume is `EmptyVolume` in [fat.h](fatfs/fat.h): the boot block and the free-cluster hints, a
backup of each, two copies of the file allocation table, and the root directory's one cluster, which
holds the label. Its clusters are of the sizes Microsoft's specification gives for the volume's size,
and start on a multiple of that size. A partition is too small for FAT32's least number of clusters,
65525, below 33 MB with blocks of 512 bytes, and below 257 MB with blocks of 4096; `mkfat` makes no
FAT12 or FAT16, which this system does not read.

The boot block, without which nothing is mounted, is cleared first and written last, each behind a
flush. The last megabyte of the partition is cleared too, where a desktopfs volume has the second
copy of its superblock, so that one formatted over is not found by it.

[fatvolume_test.py](../tools/fatvolume_test.py) checks the fields on the build machine, and has
mtools write a file to the volume and read it back. `useFatFormatting`, in the suite's
`usePartitioning`, formats a partition with `mkfat`.

## Changing a label

`partition label` changes the label of the volume mounted from a partition, and `""` takes it away:

```sh
partition label /Volumes/Photos Archive
```

The mount table has the new label at once. The mount point keeps its name, since files may be open
through it, and takes the new one when the volume is next mounted, such as at the next boot. A
desktopfs label is any text of at most 64 bytes of UTF-8, and is written to both copies of the
superblock as [a mark](#marking-a-user-volume) is. A FAT one is at most eleven characters, ASCII
letters, digits, spaces and the punctuation a short name may have, and the letters are kept in upper
case, as other systems write them. It is written to the root directory's label record, which is the
one that counts, and then to the boot block and its backup.

This is `Vfs.setLabel` ([vfs.capnp](vfs/vfs.capnp)), which any program that sees the whole namespace
may ask, since it could change everything else on the volume. A [boot partition's](files.md#boot-partitions)
takes `vfs:boot`, as writing one does. A sealed volume, a snapshot, a replica, a locked volume and
one on a device that cannot be written keep the label they have.

## The system and user volumes

The VFS chooses two volumes for particular roles and mounts each at a path of its own,
and mounts every other recognized volume but system volumes under `/Volumes`, writable as
far as its device and format allow.

The **system volume** is mounted read-only at `/Desktop`. The build records the
seal of the system volume it made in the boot archive, as
`/Desktop/System/System.seal`, and the volume claiming that seal is the one. The
seal is a digest of the whole volume, so it identifies this build's volume by
itself.

- No match stops the namespace, and the boot with it, after logging the seal of
  every sealed volume that was found.
- Several matches are identical copies, such as a network boot's RAM disk beside
  the same build on a stick. The namespace uses a RAM disk if one is among them
  (the `memory` medium in Block `info`), else the first found.
- Losing the chosen volume while the system runs stops the namespace.

Only the chosen copy is mounted, so only its seal is verified at boot. Every other
sealed volume, whether another copy or another build's, such as the one kept to
[fall back to](../kernel/boot.md#falling-back), has no path: it is not a place for a
person's files, and nothing can be written to it. `Vfs.spareSystems` lists them with
their seals, by which an install tells what each slot holds, and `Vfs.verifySystem`
checks one against its seal. Both are for callers that see the whole namespace.

The **user volume** holds everything that belongs to the person rather than the
sealed system. It is mounted at `/User`, and not under `/Volumes`, and `/Home`
links to `/User/Home`, a directory the VFS creates if absent; what else it holds is
in [What the user volume adds](#what-the-user-volume-adds). With `user=none` it is an
ordinary volume under `/Volumes`.

It is chosen from the volumes found at boot. Those that can be it are the
desktopfs volumes made to be one, [formatted](#formatting-a-partition) or
[marked](#marking-a-user-volume) as user volumes, which a flag in the superblock
says, and which are neither sealed nor [replicas](#replicas). The build's data
volume is one.

- One is the user volume, so a stick, a virtual machine and a network boot on a
  machine with no other each find their data volume with nothing recorded.
- Several leave the choice to the person, for that boot: the [lock
  screen](lock.md#unlocking-at-boot) lists them, with the first that came with the
  system selected, and the session starts once one is chosen. One that came with
  the system is on the system volume's disk, or for a system on a RAM disk, on
  another RAM disk, as a network boot brings its data volume. So a second stick
  plugged in at boot takes nothing from the one booted with unless the person says
  so.
- None leaves `/User` and `/Home` absent for the rest of the boot.

The volumes a person chooses between are under `/Volumes` until they choose, and so is
a locked one until it is unlocked. Then it moves to `/User`, which is the same mount
under another path: directories already open on it go on working. The others stay
where they are, and so does one that cannot be written, which cannot be the user volume.

`user=` on the boot command line names the user volume by identity, a volume's
format-qualified UUID or serial, whether or not it is marked, or names none with
`user=none` (see [library/commandline.md](../library/commandline.md)):

- The one volume with that identity is the user volume, and nothing is asked if it
  is in the clear.
- If it is locked, the lock screen asks for its password, and lists the marked
  volumes beside it, any of which can be chosen instead.
- Several with that identity are copies of one person's files that have diverged,
  so the lock screen asks which.
- No match leaves `/User` and `/Home` absent until a matching volume appears.

Once the boot has its user volume:

- A volume appearing while `/User` is in use is left under `/Volumes`. One whose
  disk is found only after the boot had a single volume to use, such as a slow USB
  disk, is not offered. While the lock screen waits, it joins the list.
- Removing the user volume withdraws `/User` and `/Home` and the system carries on.
  Files open on it fail with `kCanceled`, and the same volume coming back, by its
  identity, is mounted at `/User` again, at once unless it is locked. No other volume becomes the user volume after
  boot, except one `user=` names when none was chosen, so plugging one in cannot
  change a running system's `/User`.
- An [encrypted](#encryption) user volume leaves both absent until it is
  unlocked, and the session does not start until then; see
  [lock.md](lock.md#unlocking-at-boot). The flag is outside what is encrypted, so
  a locked volume can be chosen; whether it is a replica is known only once it is
  unlocked.

`Mount.user` in `Vfs.mounts` marks the volume at `/User`, or the locked one to be. The
rule is [uservolume.cpp](vfs/uservolume.cpp), tested on the build machine.
`Vfs.userVolumes` and `Vfs.chooseUser` ([vfs.capnp](vfs/vfs.capnp)) are the lock
screen's half, which need `vfs:unlock`.

### What the user volume adds

Beside `/User/Home`, which holds only what the person and their programs put there,
the user volume mirrors the parts of `/Desktop` a person can add to or change, so
tools that walk a home directory do not walk installed software:

| Directory | Combined with the system's |
|---|---|
| `Settings/` | The user layer over `/Desktop/Settings`; see [library/settings.md](../library/settings.md#domains) |
| `State/` | Not a layer: what programs remember for themselves; see [library/settings.md](../library/settings.md#program-state) |
| `Apps/<Bundle>/` | A bare name resolves here after the system's programs, and a bundle's own `Libraries/` comes before `/Desktop/Libraries` for its process only; see [library/loader.md](../library/loader.md#application-bundles) |
| `Fonts/` | A family and style here hides the system's; see [library/drawing/README.md](../library/drawing/README.md#where-fonts-are-found) |
| `Color/` | Display profiles, a name here hiding the system's; see [color management](color.md#characterizing-a-display) |

The VFS creates `Home/` and `Apps/` before it mounts the volume at `/User`, so a bundle
can be unpacked into `/User/Apps` on a new one. Only `Home/` is needed: a volume with no
room for `Apps/` is mounted without it. The others are made by whatever first installs
into them, and a consumer treats a missing directory as empty. Each consumer searches `/User` and then
`/Desktop` itself, in the order [layers.h](../user-include/base/layers.h) gives,
and knows which root a file came from. The VFS does not union directories: a union
would need rules for shadowing, deletion and watching, and would hide whether a file
came from the sealed volume.

**The user volume wins.** This is a system for a person who administers it, so what
they add overrides what ships. The rules every category follows:

- **Only the selected volume is a layer.** Bundles on any other volume, such as a
  flash drive, run by absolute path, but that volume's fonts and settings are never
  read. Plugging in a stick cannot change the system.
- **Nothing needed to mount the user volume can come from it.** The boot archive's
  services, the Loader, Volumes, the VFS, DesktopFs and the storage drivers start
  before `/User` exists. Services resolve only from `/Desktop/Services`.
- **Overrides apply to what starts or opens after the volume attaches.** A running
  program is not replaced, and a process reads the font directories once, the first
  time it asks for a font.
- **`user=none` is the way back.** It boots with no user volume and so with no
  overrides, which recovers from a broken override of `Shell` or a system font, and
  must keep working.
- **Overrides are trusted completely.** Anything that can write to the user volume
  can change what system applications run and which fonts every process parses.
  Sandboxing, application identity and signing should revisit these rules rather
  than add exceptions to them.

How services, drivers and firmware on the user volume would combine with the
system's is proposed in [user-volume-proposal.md](user-volume-proposal.md).

### The user name

The user volume's label names the person using the system. The user name is the label in lower
case where that is a user name: at most 32 ASCII letters, digits, `.`, `_` and `-`, not starting
with `-`, not all digits, and neither `.` nor `..` ([username.h](../user-include/base/username.h)).
Any other label, and no user volume, makes `user`. So a volume labeled `Andrew` makes `andrew`, and
one labeled `Andrew's files` makes `user`. [Setup](../apps/setup/README.md) asks for a user name
where it makes a user volume, and labels the volume with it, and `partition prepare` takes one with
`--user`. The label is in the superblock, which [encryption](#encryption) leaves in the clear, so
the [lock screen](lock.md#unlocking-at-boot) lists the volumes it offers by the names of the people
they belong to.

- **What gives it.** `getpwuid()`, `getpwnam()` and the rest of the user database, `getlogin()`,
  and `/etc/passwd` and `/etc/group` ([settings files](files.md#settings-files)) give it as the name
  of the one user, ID 1000, and of its group ([users.cpp](../library/base/mlibc/users.cpp)). So
  `whoami` prints it and `ssh host` logs in to `host` as it.
- **Which label.** It is the label of the volume this boot chose as the user volume, from when that
  volume goes to `/User`, which `Vfs.userLabel` ([vfs.capnp](vfs/vfs.capnp)) answers. Until then,
  while the lock screen waits for a choice or a password, it is `user`. A
  [new label](#changing-a-label) for `/User` changes it at once, and a user volume that is removed
  keeps it, since `/User` waits for that volume to return.
- **How it reaches programs.** The [Time service](time.md#the-systems-zone) follows the label and
  publishes the name on the page it publishes the system's zone and host name on, which every
  program's C library maps, so a change reaches running programs without a message. A program that
  kept the name, as a shell keeps `$USERNAME`, has the old one until it starts again. While the page
  cannot be had, as in a program without libbase-cpp, the C library gives `user`.

The suite's `useUserName` ([apps/testsuite/username.cpp](../apps/testsuite/username.cpp)) checks
that each of those gives the name `/User`'s label makes, follows a new label, and gives `user` for a
label that makes none; `meson test "user names"` checks the rule on the build machine.

### Adding files from the host

`tools/mkdesktopfs.py --update` writes an image's live tree again with files
added, replacing any already at the same path, and keeps its label, identity and
size. It drops the volume's snapshots, refuses a sealed or damaged volume, and
reads a disk image's volume at the 1 MB offset the build writes it at. With
`--grow`, a volume too small for what it holds is enlarged, to a whole number of
64 MB with at least a quarter of it free, and a disk image's partition with it.
`--free` counts a volume with less than that many bytes free as too small. The
image is written sparse, so the room costs nothing on the host until it is
used. An update reads, checks and writes again every block in use, and holds
what the volume's files hold in memory; free space and the holes in a file cost
neither. libxxhash, which ccache brings on macOS and apt on Linux, computes the
checks: without it they are computed in Python, which takes minutes for each
gigabyte in use. This is
how a bundle or game data reaches the data volume a QEMU run uses, with the
machine stopped:

```sh
tools/mkdesktopfs.py --update out/aarch64/production/Data.img \
    --tree /Apps/Doom ../DesktopOS-Ports/out/aarch64/Doom \
    --entry /Home/Doom/doom1.wad doom1.wad
```

`--tree` places a directory's files, as programs (mode 0755) where they are executable
and 0644 elsewhere, `--entry` one file (0644) and `--executable` one program (0755). `--remove` takes a file or directory out first, so a bundle
replaced with `--remove /Apps/Doom --tree /Apps/Doom ...` keeps none of its old
copy's files; `ports.py install` in the ports repository does that (see
[library/sdk.md](../library/sdk.md#ports)). The build replaces that copy of `Data.img`, discarding what
was added, only when it makes a new image, which is when the image's own inputs change (see
[building.md](../building.md#the-build-directories)).

### A first boot

A disk image is smaller than what it is written to, and every copy has the build's data volume
under the build's identity: `Desktop.usb` on a stick, and a virtual machine's `User.disk`, which
`tools/run.py --disk` boots beside its `System.disk`, as the release packages them. The first time
the system boots with one, its data volume takes the rest of the disk and an identity of its own,
before `/User` is mounted and without a restart:

1. **The partition.** The build gives the data volume's partition the unique GUID
   `7b1b55ce-913a-474c-b991-946c57f7f26e` and places it last on the disk
   ([mkdiskimage.py](../tools/mkdiskimage.py) `--first-boot`). Volumes, reading a GPT disk's table
   before it carves the disk into partitions, looks at the partition reaching furthest; on a
   writable disk that is not a RAM disk, if it has that GUID, Volumes ends it on the last megabyte
   boundary before the disk's backup table and gives it a random GUID. It writes the backup array
   and header at the disk's end and flushes, then the protective MBR, the primary header and array,
   and flushes. A disk with no megabyte to spare past the partition is left alone, GUID and all.
2. **The identity.** The VFS gives the chosen user volume a random identity
   (`FileSystem.renewIdentity`) when its identity is the build's, which it reads from the boot
   settings as `system.boot.firstBootVolume`, no `user=` named a volume, it is not locked, and it is
   a partition in a GUID partition table, on a disk that is not a RAM disk. DesktopFs writes the new
   UUID to the superblock's copy at the volume's end, flushes, writes block 0, and flushes.
3. **The volume.** Mounting it then [grows](#growing) it to fill the partition.

Each step is decided by what is on the disk, so one a stop cut short is done at the next boot.
Volumes also makes the primary table again from the backup when the primary does not check and
the backup at the disk's last block does, which is how a stop during the primary's write finishes.
Neither step changes which volume is `/User`, since it is [chosen](#the-system-and-user-volumes)
by its flag rather than its identity. Where a step does not belong, nothing calls for it:

- A network boot's RAM disks are a memory medium, so its data volume keeps the build's identity
  and size.
- The data volume `tools/run.py` boots by default, `Data.img`, is a disk of its own, with a master
  boot record, so it is neither renewed nor extended.
- A disk partitioned by hand has no partition with the GUID, and a volume
  [formatted](#formatting-a-partition) on it has an identity of its own.

[guidtable.cpp](volumes/guidtable.cpp) is the table rule, tested on the build machine with images
[tools/gpt.py](../tools/gpt.py) makes. The suite's `useFirstBoot` checks a disk after its first
boot when `tools/run.py test --disk` runs it, with `--fresh` for a disk that is new. A run without
`--fresh` boots the build's `System.disk` with the `User.disk` earlier runs wrote, as an update of a
release's virtual machine does.

### A persistent user volume

The build's data volume has the same UUID in every build and on every medium
made from one until [a first boot](#a-first-boot) gives a disk image's copy one of
its own. A network boot's RAM disk and `tools/run.py`'s `Data.img` keep it, and are
scratch user volumes rather than ones to keep. One meant to last has an identity
of its own:

- **A USB stick.** `tools/deploy.py write` writes the image, whose data volume
  takes the rest of the stick and an identity of its own when the stick first
  boots, and is its `/User` without `user=`. `tools/deploy.py user` gives a
  stick's data volume a new UUID and writes `user=` naming it to the stick's
  command line, so its `/User` is that volume whatever else is attached, and a
  network boot can name it the same way. Changing the stick's command line with
  `deploy.py` keeps its `user=`.
- **A virtual machine's user disk.** A release's virtual machine keeps its data
  volume on a disk of its own, which takes the rest of the disk and an identity of
  its own at its first boot. Each package's `update.sh` copies a later release's
  system disk into an earlier copy of the machine and keeps its user disk; see
  [tools/release.py](../tools/release.py).
- **A partition of a disk**, such as one beside Linux on the internal SSD. Make an
  empty partition with [`partition create`](#partitioning-a-disk) or another
  system's partitioning tool, of any type, then [format it](#formatting-a-partition) from this system with `mkdesktopfs`, or
  from Linux with a checkout of this tree, which needs only Python 3:

  ```sh
  sudo python3 tools/mkdesktopfs.py --output /dev/nvme0n1p5 --user-volume --label alex --uuid random
  ```

  Either writes only what an empty volume uses and prints the identity, such as
  `desktopfs:1b4e28ba-2fa1-11d2-883f-0016d3cca427`. Volumes reads partition
  tables on disks with 512- to 4096-byte blocks, behind NVMe, SATA through AHCI,
  USB storage or virtio. A system on the internal disk is
  [installed](../kernel/boot.md#installing-to-a-disk) from a network boot.

  Formatted as a user volume, with `--user` here or `--user-volume` from Linux, or
  [marked](#marking-a-user-volume) as one since, a volume is found [without
  `user=`](#the-system-and-user-volumes), and where there are several, `user=` names
  the one to start with. Its label is [the user name](#the-user-name).

A network boot brings a data volume of its own, so on a machine with a user volume
the lock screen asks which; `tools/netboot.py serve production
--command-line "user=desktopfs:…"` names one instead. See
[kernel/boot.md](../kernel/boot.md#network-boot). The volume is formatted for
this build's desktopfs version, and a later version refuses it until it is
formatted again.

### Marking a user volume

`sysinstall --set-user-volume` marks a volume as a user volume, and
`--clear-user-volume` takes the mark away. Each names the volume as `sysinstall`'s
other options name a partition: by mount point, partition layer name or unique
GUID. `sysinstall --list` notes each marked volume as `[user volume]`, and the one
at `/User` as `[/User]`:

```sh
sysinstall --set-user-volume /Volumes/Photos
```

The mark is the superblock's flag, written to both copies of the superblock as
[a first boot](#a-first-boot) writes a new identity: the copy at the end, then
block 0, each flushed, so a stop part way leaves the volume as it was. Only a
desktopfs volume the system writes can be marked, not a sealed one, a snapshot or
a replica, and not a locked one until `lock unlock` unlocks it. Nothing changes
until the next boot: the mount table's `userVolume` says what is marked, and
`/User` stays as it is, as it does for a volume plugged in. With `user=` on the
command line, a mark only puts its volume on the list when the lock screen asks.

Marking is `Vfs.setUserVolume` ([vfs.capnp](vfs/vfs.capnp)), which only a program
given `vfs:boot` may ask, since which volume the next boot trusts as `/User` is
the boot configuration's to say, as `user=` on an installed system's command line
is ([commandline.md](../library/commandline.md#on-an-installed-system)); so
`sysinstall` is run from the launcher's Run row. `marksUserVolumes`, in the
suite's `useFormatting`, marks `Format.disk`'s volume and takes the mark away, and
reads each back from the volume mounted again.

## Mount point names

A volume under `/Volumes` is named by its label, or `Untitled` without one. Labels
are matched ignoring case. When volumes share a label, each is named for the kind
of device it is on, which `VolumeRegistry.describe` reports from the disk's Block
medium: `Data (SSD)` for NVMe, `Data (SATA)`, `Data (USB)`, `Data (RAM disk)`
and `Data (Virtual)` for virtio. Two of one kind are numbered, as in
`Data (USB 2)`. A device of unknown kind falls back to `Data`, `Data (2)`.

At boot every volume sharing a label is qualified. A volume that arrives later is
qualified if a mounted volume has its label, and the mounted one keeps its name,
since paths through it may be in use. So a stick labeled `Photos` plugged into a
machine with one other `Photos` volume becomes `Photos (USB)` beside a plain `Photos`.
The user volume has no name here, but its label counts as a mounted volume's: where it
is labeled `Data`, a stick labeled `Data` is `Data (USB)`.
Numbers depend on the order volumes are found; the user and system volumes are
chosen by identity and seal, never by these names. The rule is
[naming.cpp](vfs/naming.cpp), tested on the build machine.

## Block cache and removable media

`library/filesystem` caches small `Reader::read` requests for repeated metadata
access. `readInto`, used to fill file-cache pages, bypasses this cache. Writes
invalidate overlapping entries before submission; reads overlapping intervening
writes are not cached. All writes to a mounted volume must pass through its Reader
for this invalidation to remain correct.

Every transfer goes through one of the Reader's buffers, which the block driver lends
(see [Block buffers](../drivers/README.md#block-buffers)): up to four 64 KB buffers
for reads and four 256 KB buffers for cache fills and writeback, borrowed as they are
first needed, and four 1 MB buffers for a prefetch's background reads. A volume that
is probed and not mounted borrows one.

Background work, a prefetch's reads and the discards, goes through a second connection,
a window the Reader opens within its partition's (`Block.openWindow`) when it first
needs one, with buffers of its own. A driver with several queues serves each
connection on whichever has the fewest, so on NVMe that work has a queue and a thread
of its own and the reads page faults wait for do not queue behind it. On a connection
that opens no windows, it shares the Reader's.

Volumes watches complete block-device membership snapshots. VFS watches volume
snapshots, probes arrivals and names each one's mount point. Device, volume and
namespace identities are monotonic within a boot.

`VolumeRegistry.describe` reports where a partition is: its disk, scheme, first
block and length, and for a GPT its type GUID, unique GUID (Linux's `PARTUUID`)
and name. `VolumeRegistry.claim` hands out the only working channel to a partition
for rewriting it whole, as `sysinstall`, `mkdesktopfs` and `mkfat` do: channels opened earlier fail with `kCanceled`, the
partition leaves the membership, and the VFS withdraws its mount as it would a
removed disk's. When that channel closes, the partition returns under a new name,
so the VFS probes what was written rather than trusting what it cached. See
[volume.capnp](volumes/volume.capnp).

Each channel to a partition, opened or claimed, has a connection to the disk of its
own, so the buffers its holder borrows are that channel's alone and return to the
driver when it closes. An opened channel is a window the driver serves
(`Block.openWindow`), which Volumes opens on its own connection to the disk with the
partition's first block and length: the driver applies the window's bounds, and the
holder's transfers reach it directly rather than through Volumes, which forwarded
every one, a round trip on its single thread each. Volumes closes a partition's
windows when it is claimed, and the driver closes them all when Volumes' connection
ends, as when the disk is withdrawn. A claim's channel is still served by Volumes,
which forwards to the disk, so it sees the channel close and returns the partition;
so is an opened one on a driver that does not open windows.

Surprise removal withdraws the mount, cancels outstanding I/O, discards dirty state
and revokes pager-backed mappings. Old handles fail with `kCanceled`; cached writes
are not sent to absent media. What removing the system or user volume does is
described [above](#the-system-and-user-volumes). Non-USB buses are not rescanned.

### Ejecting a disk

What programs write stays in memory for up to about five seconds before a volume writes
it back, so a disk pulled just after a save can lose the save. `Vfs.eject`
([vfs.capnp](vfs/vfs.capnp)) makes a disk ready to be removed: it writes back every volume
on it, withdraws their mounts, and answers once the device has confirmed it holds
everything. The volumes are not mounted again until the disk is unplugged and plugged back
in, since the namespace mounts only volumes that are new to it. Files does it from its
[sidebar](../apps/files/README.md#ejecting-a-disk).

What is open on the disk answers `kCanceled` afterward, as when it is pulled, so eject
first asks each volume's service what is being written (`FileSystem.writing`). If
anything is, it answers those paths and changes nothing, unless `force` is set. A file is being
written while a program has it open and has changed it through that descriptor, or has stored
into it through a mapping it still has; a name is while it is being made, moved or removed.
A file open only to be read does not count.

The disk goes in two steps. Every volume on it is written back while all are mounted, and
one that cannot be leaves the disk as it was. Then each is withdrawn, and
its service writes back what changed meanwhile, letting no further change in, and lets go of
it (`FileSystem.eject`). A volume that fails there is mounted again.

`kBusy` refuses the disk that holds the running system or the user volume, a locked one
included. `Mount.ejectable` marks the volumes of the USB disks that are not refused. Only a
program that sees the whole namespace may eject.
The suite's `useUsbHotplug` ejects its USB stick, and reads what it wrote once the stick is
plugged back in.
