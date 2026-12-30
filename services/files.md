# Files, paging and the namespace

A regular file is exposed as a pageset and a byte window. Clients map it and access
its pages; the kernel caches those pages and asks a user-space filesystem service
to supply missing contents. Multiple opens of an inode share its cached pageset.

```text
Vfs.root -> Directory.open -> File.map -> pageset + offset + size
                                             |
                                         memory fault
                                             |
                         kernel pager request -> filesystem -> block device
                                             |
                                      pagerSupplyPages
```

[filesystem.capnp](filesystem.capnp) defines file and directory operations.
[format.h](../user-include/filesystem/format.h) defines the filesystem implementation
API. Refer to these declarations for exact fields and methods.

## Pagesets and faults

A `Pageset` has one of three sources:

- Zero: anonymous pages created on demand, with optional volatile or compressed state.
- Fixed: a physical range such as the boot archive, device registers or contiguous device
  memory.
- Pager: pages supplied by a service through a kernel pager object.

The source controls how a missing page is produced. Shared slot and mapping machinery
handles allocation, dirty state and reclamation. The slots are a sparse table, so a
pageset costs what it holds rather than its size, and a file has no size limit from it
(see [Pageset slot tables](../kernel/memory/memory.md#pageset-slot-tables)). Fixed
ranges compute addresses without one. Scattered device memory has the zero source but is
pinned: every page is produced at creation, and none is compressed, discarded, moved
or reclaimed (see [Devices](../drivers/README.md#devices)).

On a pager miss, the kernel groups a run of missing pages into a request and marks
them pending. Other faults in that run share the request, which also says which page
was needed first. The port packet uses request-owned storage rather than requiring queue
allocation. Supply, failure and detach wake waiters, which retry against current mapping
state. A failure or a refused write answers each page of a request apart, carries its error
back to whoever waits for that page, and leaves nothing on the page: the next access asks the
pager again.

The mapping can install translations for already-present pages ahead of the fault.
Pager supply moves frames from the staging pageset after revoking its old mappings;
the emptied source offsets can produce fresh zero pages on later access. Supply gives
every slot of its range a table entry before changing any, and answered requests are
gathered on an intrusive list, so recording a completion cannot fail after page
ownership has transferred.

A system call that reaches user memory produces its pages through `AddressSpace::touch`
([memory.md](../kernel/memory/memory.md#user-memory)). Ordinary callers may wait for
paged data. A thread serving pager requests must not wait on its own pager; its staging
memory must also remain usable without recursive pager work.

## Filesystem services

`library/filesystem` implements the common file and directory servers, pager loop,
per-inode cache, staging pools, writeback and block reader. A format supplies probing,
directory records, metadata and storage operations.

`Format::extent` returns a device block and a consecutive byte length. Block zero
with nonzero length denotes a hole; zero length ends the file. The fill path leaves
holes zeroed and continues to later extents. Compressed files use `Format::fetch`
to produce bytes instead. See [storage.md](storage.md) for desktopfs compression.

Separate staging and metadata-read pools avoid a fill holding the only buffer that
its format needs to read metadata. Concurrent requests wait for available buffers
rather than failing merely because another transfer is in flight.

ArchiveFs returns a window into the boot archive's existing pageset. Payloads are
page aligned and padded with zeroes. Disk files use their own pager-backed pagesets,
and [temporary files](#temporary-files) anonymous ones. Every form returns an offset
and byte size, so clients need no format-specific path.

There is no `File.read` RPC. libc reads regular files by copying from their mappings.
Terminals and [devices](#devices) instead expose [Stream](terminal/terminal.capnp),
which is not mappable, and [pipes](#pipes) are rings in pages their holders share.

### Formats without a device

A share another machine serves has no blocks to name, and changes without the volume
changing it, so a format says so of itself ([format.h](../user-include/filesystem/format.h)),
and its volume is served by the same library with these differences. SmbFs's
[ShareFormat](smbfs/format.h) is one, for a share another machine serves ([smb.md](smb.md)), and
VmManager's [HomeFormat](vms/volume.h) another, for the Linux guest's home
directory ([vms.md](vms.md#linux-files-on-the-host)).

- **It moves its files' bytes itself** (`Format::movesBytes`). Every fill asks
  `Format::fetch`, as a compressed file's does, and writeback hands what it collected to
  `Format::store`, up to the file's last byte rather than the end of its page. The volume's
  `Reader` has no device: its staging buffers are memory of the process's own, and a block
  transfer fails.
- **It may store several runs at once** (`Format::storesAtOnce`), since each waits for a server to
  answer: writeback collects up to that many 256 KB buffers of a file, stores them beside each
  other, and waits for them all. Any that fail are kept and stored again first the next time.
- **A run it cannot fetch fails whole.** What failed is the server rather than a block of the
  file, so the pages around it are not tried alone, as a [disk's are](#reads-that-fail).
- **Others change it** (`Format::changedElsewhere`). A directory's listing serves for a
  second (`kListingLifetime` in [volume.cpp](../library/filesystem/volume.cpp)), as Linux's
  SMB client caches attributes by default, or for 30 seconds while the format holds it
  (`Format::listingHeld`, `kHeldListingLifetime`), as a lease the server breaks when the
  directory changes does; looking a name up, opening it, walking through the directory or
  starting to list it after that lists it again first. An open file the
  new listing gives another length or time has its cached pages dropped and is read
  afresh, unless it holds writes not yet written back, which win until they are. Writing a
  file back takes back its clean pages' grants, so a file written here is checked as any
  other once its writes are back; its next store asks for a grant again, which costs the
  pager a request and the server nothing. A file something holds open and reads without
  looking its directory up again is not checked, unless a break says it changed. A file another
  machine removed or replaced has nowhere to be written back to (`Format::gone`): writeback then
  drops what was written to it here, says so in the log and fails once, rather than keeping it to
  try again.
- **What it let the volume keep, it may take back** (`Format::awaitBreak`), as SMB's lease
  breaks do. The library waits for breaks from mounting on, and does what each asks, each
  beside the others: writes the file back and has the format sync it, before the server lets
  another client at it; drops the file's clean pages, and marks its directory, or the directory
  broken, to be listed again at its next use whatever its listing's age or hold; then answers
  the break (`Format::answer`).
- **Watchers hear of it.** Whatever a new listing finds added, removed or changed is
  reported to the directory's watchers, as a change made here is. While something watches a
  directory (`Directory.watch`), the library also waits on the format for a sign that
  something there changed (`Format::awaitChange`), which a share's server gives, and lists
  the directory again each time, so a watcher hears of a change with nothing here using the
  directory. Waiting goes on while a channel that watched the directory is open; when the last
  closes, the library has the format end it (`Format::stopAwaiting`), as SMB's does by closing
  the handle it waits on. A later watch starts it again, as it does if the format stopped
  giving signs.

### Reads that fail

A file system cannot always supply a page: a disk cannot read a block, a block's contents do not
match its pointer's check, a disk is pulled out, or a share's server does not answer. `read()`,
`pread()` and what is built on them then return what POSIX has them return: the bytes before the
first page that could not be had, or `EIO` if there are none, with the file's position after what
was returned. They still copy from the file's mapping, with
[a copy that recovers](../kernel/exceptions.md#recovering-from-a-failed-page). A program that maps
a file itself is ended by a load from such a page, as `SIGBUS` ends one on Linux and macOS, or
handles the signal.

One bad block costs a reader that block. The kernel asks for a run of pages at a time, and a disk
or a check fails the read of them all, so the volume then reads them alone
(`Volume::State::salvage` in [volume.cpp](../library/filesystem/volume.cpp)), from the page the
reader needs up to the first that fails. It fails that page, supplies those before it, and gives up
the rest of the request (`pagerReleasePages`), so the pages after it are asked for when something
reads them. Stopping at the first failure bounds the wait for a disk that has stopped answering and
takes seconds to fail each read.

No failure is remembered. Each access to the page asks for it again, so a read succeeds once a
server answers or a disk manages the block, and a program that keeps trying keeps the device trying.
A write to a page that cannot be read fails with `EIO` too, even one that covers it whole, since a
page is read before it is written; a damaged file is replaced by writing a new one.

The copy costs a read nothing that can be told from `memcpy` past the smallest sizes. The time one
call takes, of a file whose pages are all in memory, on x86_64 under KVM on a Core i9-9980XE,
2026-12-25 (`tools/run.py test x86_64 --headless --tests measureCachedReads --command-line
measure=cachedreads`):

| Bytes | `pread` | `copyMapped` | `memcpy` from the mapping |
|---:|---:|---:|---:|
| 16 | 99 ns | 8 ns | 4 ns |
| 256 | 103 ns | 18 ns | 17 ns |
| 4 KB | 330 ns | 213 ns | 205 ns |
| 64 KB | 3.6 µs | 3.4 µs | 3.4 µs |
| 1 MB | 89 µs | 89 µs | 88 µs |

`useFormatting` spoils one block in the middle of a file and checks what reads and writes return
around it, and `useUsbHotplug` reads a file of a disk that was pulled out.

### Reading ahead

The kernel asks a pager for at most 16 pages a fault, from the faulting page on, and reads
nothing further ahead, so a file read in order costs the volume a request every 64 KB, and
the reader waits through each: a round trip to a share's server, and through whatever stalls the network
meanwhile, or a request through the block driver to a disk. A format may therefore have
the volume read a file ahead of a reader going through it in order (`Format::readAhead`),
into memory of the volume's own, as Linux's page cache reads ahead of its readers.

A program's code and constant data are read where its calls lead rather than in order, so
a fault in an image mapping ([code files](../library/loader.md#code-files)) asks instead for
the aligned 256 KB around it, as far as its pages on either side are unrequested
(`Pageset::kImageFaultWindow`), the most the file system library fills from one buffer, and
the mapping maps up to as many present pages after the fault. A cold launch of Chromium
waited out about 2,000 faults of 64 KB on its main thread before its first window, each a
round trip of about 1.4 ms of which the disk took 0.15 ms (the HP laptop, 2026-11-21).

The Loader also sends `File.prefetch` ([filesystem.capnp](filesystem.capnp)) for each
executable segment of 16 MB or more of a program or library it maps, before it closes the
file's channel. The file system library answers it once per file while the volume is
mounted: four coroutines read the range a 1 MB piece at a time, each taking the next, in the
reader's background buffers, whose transfers go through a second connection to the device, a
window the reader opens within its own. A driver with several queues, as NVMe has, serves that connection on
another, so a fault's fill waits for neither a buffer nor the prefetch's commands. Each worker
starts a piece, and supplies it, only when the volume's executor has nothing else to do
([`Executor::idle`](../library/executor.md#background-work)), so the fills faults are waiting
for go first and the prefetch takes the time the volume spends waiting for the device. Pages a
fault has had meanwhile are left as they are: the kernel skips pages already present. It stops
once the file is written or released.
A later launch finds the pages unless memory pressure took them, and then faults them in as
above. Other file systems ignore the hint.

The volume follows up to four readers of each file from the faults they make, since
`read()` copies through a mapping and the volume hears of nothing else. A fault where
none was expected starts following a reader; its next fault in order starts reading it
ahead, in chunks of 1 MB, several in flight, up to a window of 2 MB past where the
reader is, doubling with each chunk it reaches up to what the format allows. A share's
chunk is one `Format::fetch` and so one request to its server; a disk's is read into the
volume's claimed buffers, the only memory the block driver reads into, 256 KB at a time,
and copied into the chunk. A fault in what was read ahead is answered from memory: the
chunk holding it, and any before it the reader skipped, are given to the kernel whole,
waiting for one still being read, and the reader is read further ahead. Its next fault is
at the next chunk, so the volume hears how far it has got once a chunk. A fault that
skipped a whole chunk shows a reader striding through the file rather than reading it, as
one reading where each of a film's clusters begins does, which reading ahead would give
the whole file for a page a stride: what was read ahead of it past the fault goes, and it
is followed again from there, read ahead once two of its faults come in order. A fault outside
every reader's read-ahead is filled as before. A volume holds at most 32 MB read ahead of
all its readers at once; a reader past that goes on being filled as before beyond what it
was read ahead.

What was read ahead is dropped whenever the file's pages are (a lease's break, or a
change seen elsewhere), when its length changes, when it is written or holds writes not
yet stored, when nothing has it open, and when the volume goes. A fault waiting for a
chunk that was dropped meanwhile is filled as before rather than given the chunk. The
format is asked at each fault, so one that can no longer promise that what it reads
stays what the file holds stops reading ahead there: SmbFs reads ahead 8 MB while a lease
lets it cache the file's reads ([smb.md](smb.md#leases)), and desktopfs and FAT, whose
files nothing else changes, always read ahead 4 MB.

## Namespace and mounting

`Vfs.root` returns a directory capability, and `Vfs.mounts` lists the mounts; see
[vfs.capnp](vfs/vfs.capnp). The client walks paths one component at a time,
including symlinks, in `library/base-cpp/vfs.cpp`. The root is obtained by opening
the `vfs` service: the whole namespace, or what a [file view](#file-views) holds.

Filesystem manifests declare a `filesystems` key. VFS asks candidate services to
probe a source; the first successful probe supplies the mount. Names in the manifest
identify formats for configuration and diagnostics; they are not disk signatures.
Probe results are retained for mounting rather than discarded and reread.

The Loader uses archive images for bootstrap and namespace files after the system
volume is available. Both feed the same image-placement machinery.

`/tmp`, `/dev` and `/etc` are the mounts with no volume behind them; see
[Temporary files](#temporary-files) and [POSIX names](#posix-names). `/tmp` is also where
programs name `AF_UNIX` sockets, and `/dev` where an installed application names its own; see
[local sockets](local-sockets.md#names).

### Attached sources

A file system service can serve sources the namespace never finds on a partition, such as
the shares SmbFs connects ([smb.md](smb.md)) and the Linux guest's home directory VmManager
serves ([vms.md](vms.md#linux-files-on-the-host)). It mounts one with `Vfs.attach`, naming
itself, the source and a qualifier, and the namespace asks it for the source's label and
identity (`FileSystem.probe`) and mounts it under `/Volumes` as it would a volume of that
label (see [storage.md](storage.md#mount-point-names)), qualified by the service's
qualifier, a share's server, rather than by a device's kind: `Media (nas.local)`. From then
on the mount is like any other: it is listed by `Vfs.mounts` and flushed by `Vfs.flush`,
and opening it asks the service for its root. `Vfs.detach` withdraws it as a removed disk's
volume is withdrawn, and asks the service to unmount it, and so does the service's
connection to the namespace closing, as when the service ends.

Only a connection given `vfs:attach` may attach or detach, and only the sources attached:
a volume on a partition is the namespace's alone. No bundle may declare the scope
([loader.md](../library/loader.md#declared-use)); SmbFs and VmManager do.

### The namespace table

Opening a mount point asks its file system for a new root channel, since a channel has one
reader and the one Vfs holds can only be given away once. So the C library
([files.cpp](../library/base-cpp/files.cpp)) asks for each of the namespace's own names once and
keeps the answer for as long as the process lives: the channel for a mount point or `/Volumes`,
and the target of a link. A walk starts at the deepest mount it knows along the path, and a path
through `/Home` has its link replaced before anything is sent. Each process pays one
`FileSystem.mount` and one `readLink` for a volume, and nothing per path after that; what is on a
volume is walked every time, since the file system can change it without the namespace knowing.

A name the namespace has but this process has not asked about is never recorded as missing, so
a volume that appears is seen. One that is removed fails what the process held with `kCanceled`
or `kPeerClosed`; the walk then forgets the table and starts again from the root. So does a file
it could not open as asked, since a [file view](#file-views) can be widened after a channel was
opened under it and a read-only one kept, and starting again picks up the wider view.

### Walking a path

On a volume, a walk asks for the directories before a path's last name with one
`Directory.walk` rather than an `openDirectory` each
([vfs.cpp](../library/base-cpp/vfs.cpp)), and so does a walk to a parent. The file
system opens them in turn and serves one channel, for the last, rather than one for
each. It stops at the first name that is not a directory it reaches on its own, such
as a link, a missing name or a mount point, and says how many it opened, and the walk
goes on from there a call at a time, which reports what that name is. The namespace's
own directories and a file system that does not walk answer `kNotFound`, and the
walk then goes a call at a time to its end. A directory of a [file view](#file-views)
walks as far as the view sees, passing one walk to the file system below, and stops at
the first directory the view holds whole, which comes back as the file system's own
channel.

Measured with `measure=manyfiles` ([storage.md](storage.md#many-files)) on 2026-11-10,
under Hypervisor.framework on an Apple M4 Mac mini: opening and closing a file six
directories below `/Home` took a median of 74 µs and 44 µs of DesktopFs, against
211 µs and 134 µs a directory at a time, and 69 µs for a file in `/Home` itself.

A directory descriptor keeps its own channel too, and a walk relative to it starts there, so
`fstatat(descriptor, name)` costs a lookup in that directory and reaches it however the path to
it has changed. A path's own `..` is the exception: it is removed as text
([symbolic links](#symbolic-links)), so such a walk goes by the descriptor's name from the root.

## File views

A program started with a file view sees subtrees of the one namespace, each read-only or
writable, at their real paths. Anything outside them is missing: walking to it, listing it and
`Vfs.mounts` all behave as if it were not there. Views hide; they never rename, so a path means
the same thing in every process. A view comes from a [restricted launch](../library/loader.md#restricted-launch)
(`files` in [loader.capnp](loader/loader.capnp)), which must be within what the launcher sees, or
from [opening](../library/loader.md#opened-programs) a program, and bounds everything the program
launches in turn; a program without one sees what its launcher sees. The rules are in
[view.h](../user-include/filesystem/view.h):

- A grant is an absolute path without `.` or `..` and whether what is below it may be written. The
  deepest grant holding a path decides, so a writable grant can sit inside a read-only one and the
  other way round. Paths match ignoring case, as names do.
- The Loader tells Vfs a session's view with each `vfs` connection, as scopes (`view`, then
  `read:` or `write:` and a path), and walks a program it launches, with its bundle's manifest and
  libraries, as the launcher sees the namespace, so a program outside the launcher's view is
  missing too.
- Vfs resolves a grant through the links it makes, `/Home`, `/usr` and `/bin`, since a walk
  through `/Home` continues in the directory it names.
- Where a grant holds a directory whole, opening it returns the file system's own channel,
  restricted if the grant gives it only to read, and nothing passes through Vfs. A directory the
  view holds only part of, the root, `/Volumes`, or a directory that leads to a grant or has one of
  other rights below it, is served by Vfs: it lists only what the view sees, and a watch of it
  reports the changes the directory under it reports, or the namespace for the root and
  `/Volumes`, to names the view shows, waiting through the rest. It makes, removes, renames, links
  and sets the time and mode of only a name the view holds whole and lets be written, so a file
  chosen to be saved can be made, and otherwise makes only a missing directory on the way to grants
  where the view lets it be written, such as `/User/State` on a new volume; it changes nothing
  else, so the names leading to a grant cannot be moved or replaced. A move between it and any
  other directory but one the file system serves whole is refused as one between mounts is, and so
  is a move into it, which goes to the file system it cannot see; `mv` copies instead.
- A few paths on the user volume are read-only in every view whatever it grants, so a confined
  program cannot plant code or policy that an unconfined one later follows: the settings (which
  hold what sandbox profiles allow), the bundles in `/User/Apps` and `/User/State/Policy`, where
  the [Policy service](policy.md) keeps what a person approved applications to do and the files
  given to them. `kProtected` in [view.h](../user-include/filesystem/view.h) lists them, and
  `view::protect` applies them. Nothing at or below one is writable, however a grant names it,
  since the system's own policy changes only through the
  [trusted path](../security.md#policy-and-the-trusted-path), which a file dialog is not.
- **The home directory's dot entries** are the person's configuration: what zsh, ssh and git
  read as they start, and the tokens and keys programs keep in `~/.config`, `~/.npmrc` and the
  like. In a confined view, a dot entry directly in the home directory is missing unless a grant
  names it, or something below it, so a grant of the home directory or of `/User` neither shows
  nor lists them, and the home directory and what holds it are served by Vfs, which leaves them
  out. Making one there is refused with `kAccessDenied` whether or not it exists, so the refusal
  does not say which are there. One a grant names is seen to read, and written only where a person chose the file for the
  program to save in a [file dialog](open.md#the-powerbox): that grant is **chosen**
  (`FileView::home` in [view.h](../user-include/filesystem/view.h)). A grant naming a dot entry is
  kept however its rights compare with the grant above it. Dot entries deeper in, such as a
  project's `.git`, are as the grants say: what a confined program writes there is a matter for
  [quarantine](../security.md#quarantine).
- A few paths on the user volume are missing from every view whatever it grants:
  `/User/State/KeyAgent`, where the [key agent](keys.md#the-store) keeps the person's keys, which
  programs use through it and never read. `kHidden` in [view.h](../user-include/filesystem/view.h)
  lists them. A grant
  at or below one is dropped, and one above it, such as a profile's `/User`, holds everything but
  it: the directory holding it is served by Vfs, which leaves it out of listings and refuses to
  walk to it or make it. A [snapshot](storage.md#mounting-a-snapshot) of the user volume holds the
  store as it was, so the same paths are missing from each one mounted, from the moment it is
  (`snapshotStores` in [vfs.cpp](vfs/vfs.cpp)).
- **The whole namespace is guarded too.** A program without a view, as a full-access terminal's
  programs, the desktop's applications declaring `"files": "all"` and the services are, sees
  everything but the key store, in the user volume and in its mounted snapshots, which only a
  program declaring `vfs:keys` sees, and with
  `/User/State/Policy` read only, which only one declaring `vfs:policy` writes (`kGuarded` and
  `view::guarded` in [view.h](../user-include/filesystem/view.h)). Only the key agent declares the
  one and the Policy service the other, with the test suite writing answers as a person would give
  them, and full access covers neither ([bounded launches](../library/loader.md#bounded-launches)),
  so the person's own programs neither read their keys nor answer for them. The
  [boot partitions](#boot-partitions) are read only to it too, without `vfs:boot`. Nothing else
  changes for such a program, which writes the settings, the bundles and startup files as before;
  the root, the user volume's own directory and `/User/State` are then served by Vfs, as above. The
  Loader's own connections and the services that attach sources see all of it.
- A view can grow while its program runs: the Loader adds files a person chose or dropped for it
  (`Loader.widen`, chosen where the person chose them in a file dialog just now) or that the
  program that launched it shares (`Loader.share`), and tells Vfs with `Vfs.extend`, which only the
  Loader's own connections may call. Every connection the program holds sees them from its next
  walk; a directory already handed out whole keeps the rights it was given with. See
  [opened programs](../library/loader.md#opened-programs).

A view bounds what Vfs serves its program, not what the program was handed: a channel given at
launch, such as a descriptor `posix_spawn` passes, reaches what it reaches. A service the program
asks to read a path reads it as the service sees the namespace, as the compositor reads a
wallpaper named in the settings.

`useFileViews` in [views.cpp](../apps/testsuite/views.cpp) checks these through AccessProbe's file
actions, `useOpening` in [opening.cpp](../apps/testsuite/opening.cpp) checks a startup file given
chosen and not, and the host test ([manifest_test.cpp](loader/manifest_test.cpp)) checks the rules.

### Boot partitions

An EFI system partition holds what the machine runs before any of the system's protections: the
loader, the kernel, the boot archive that names the sealed system volume, any
[RAM disks](../kernel/boot.md#ram-disks) beside the loader, and the
[command line](../library/commandline.md), which can name another user volume (`user=`), have the
Bluetooth driver log pairing keys (`bthci=1`) or leave devices untranslated (`iommu=0`). Whatever
can write one decides what every later boot runs, the key agent and the Policy service included.
So a boot partition is read only to every connection without `vfs:boot`, whatever it sees of the
namespace, the whole of it included, as the Policy service's answers are without `vfs:policy`.

- **What is one.** A partition whose type in its disk's partition table marks an EFI system
  partition: GPT type `c12a7328-f81f-11d2-ba4b-00a0c93ec93b`, or MBR type `0xEF`, as on
  `Boot.disk`, `Desktop.usb`, a [network boot's](../kernel/boot.md#network-boot) boot partition and
  a disk `sysinstall` installed to. The namespace asks the partition layer as it mounts a volume
  (`describe` in [vfs.cpp](vfs/vfs.cpp)), and `Vfs.mounts` lists it with `boot`. Every one
  is guarded, a removable disk's included, since firmware starts whichever its boot order reaches.
- **How.** The volume is mounted writable, since the holders of the scope write through the same
  mount, and the namespace applies the rule to everyone else's view: a grant at or below a boot
  partition's mount point is made read only, and one above it that would let it be written is cut
  off by a read-only one at it (`view::guardMounts` in
  [view.h](../user-include/filesystem/view.h)). The mount's root is then handed out
  [restricted](#restricted-directories), so nothing on it can be made, removed, renamed or written,
  or mapped to be written. It is applied again to every connection whenever a boot partition is
  mounted or withdrawn, before anything can open it, and `Vfs.mounts` lists the mount as read only
  to such a caller.
- **Who holds the scope.** [`sysinstall`](../kernel/boot.md#installing-to-a-disk), which writes a
  build, its boot counter and its command line, [`partition`](storage.md#changing-a-label), which
  changes its label, [Setup](../apps/setup/README.md), which does both, and the test suite. A
  bundle cannot declare it and full access does not cover it, so no command line starts
  `sysinstall` with it: it is run from the launcher's Run row, or by the Shell, either of which
  opens it as itself ([bounded launches](../library/loader.md#bounded-launches)).
- **A file a person allows.** A grant at or below a boot partition's mount point that is
  *chosen* keeps its write, so a confined application can change the one file a person chose for
  it to save there in a file dialog and then allowed on the trusted path, until it ends. Only the
  Open service gives such a grant, through `Loader.widen`, and only once the
  [Policy service's boot file sheet](policy.md#boot-files) was answered Allow
  ([the powerbox](open.md#the-powerbox)). This is how a person edits another loader's configuration
  or the command line in [Editor](../apps/editor/README.md).
- **What it does not cover.** A program given the partition layer (`volumes`) can write a boot
  partition's blocks, as it can any partition's; only the system's programs declare it, and only
  opened as themselves do they have it. A FAT volume of another type is not guarded, though some
  firmware would start a loader from its removable-media path. The firmware's own settings, its
  boot entries and Secure Boot among them, are beyond the system's reach.

`useBootPartitions` in [testsuite.cpp](../apps/testsuite/testsuite.cpp) checks the EFI system
partition `tools/run.py` puts on its `Format.disk`, labeled `BOOTTEST`, on both architectures, and
the boot disk's on the PC: the mount table, the suite writing it, and a terminal's shell and
AccessProbe, seeing the whole namespace and confined to a writable grant of it, reading it and
changing nothing. The `BOOT` volume that aarch64 runs attach is an ordinary FAT partition, and is
not guarded.

### Private /tmp

A shared `/tmp` would be a channel between programs with different views, and is where `AF_UNIX`
sockets are named, so a restricted launch can give a program a private one instead: `temporary` in
[loader.capnp](loader/loader.capnp) names it. The program and everything it launches then see that
tree at `/tmp`, writable, and nothing else sees it, the shared `/tmp` included. Programs whose
launches give the same name inside the same `/tmp` share it, and a name given inside a private
`/tmp` makes another nested in it (`agent/inner`), so a sandbox started inside another does not
share the outer one's. TmpFs serves each as the source `tmpfs/<name>`, another tree under the same
[limit](#temporary-files), made empty the first time it is reached and kept, like the shared one,
until the machine restarts. A view with no private `/tmp` sees the shared one only where a grant
holds `/tmp`. `useFileViews` checks this too.

### Restricted directories

`Directory.restrict` returns a second channel to a directory through which nothing can be changed:
creating, linking, removing, renaming from it or into it, setting times and modes, binding and
listening answer `kAccessDenied`, and every directory and file opened through it is restricted the
same way, a file's pages coming with no write right, so a writable mapping is refused by the
kernel. Reading,
watching and connecting to a socket are unchanged, and the channel it was made from is not
narrowed. A mount's read-only setting applies to its whole volume for every caller and is never
cleared (see `Volume::restrict` in [volume.h](../user-include/filesystem/volume.h)), so this is how
one caller is given part of a volume to read. Every file system answers it: library/filesystem's
volumes, TmpFs, PosixFs (whose devices then refuse writes) and the boot archive, whose channels are
read-only already. `useRestrictedDirectories` in [views.cpp](../apps/testsuite/views.cpp) checks it
on the data volume and on `/tmp`.

## Permissions

Every file belongs to the one user (user and group 1000, named for the
[user volume](storage.md#the-user-name); see
[the C library](../library/README.md#the-c-library)), so a mode's owner bits are the only ones
that decide anything. Group and other bits are kept and reported, and never grant or refuse
anything, since no one else exists: they say how a file is to be shared once it leaves, which
`rsync -p`, `scp -p` and `tar` carry. A mode is what `DirectoryEntry.mode`, `File.info`,
`File.map` and `Directory.info` report in [filesystem.capnp](filesystem.capnp), the twelve bits
POSIX's `st_mode` holds below the file's type; `Directory.setMode` sets one, and
`Directory.create` takes one, which the C library has masked with the umask.

| Where | Stored | Reported | `setMode` |
|---|---|---|---|
| desktopfs | All twelve bits ([storage](storage.md#metadata-and-images)) | As stored; 0700 for an object written before modes were | Stored |
| TmpFs | All twelve bits | As stored; a tree's root is 01777 | Stored |
| FAT | A file's read-only attribute | 0755, or 0555 for a file with the attribute; a directory's attribute is ignored, as Windows ignores it | Sets or clears the attribute from the owner's write bit and keeps nothing else, without failing, as Linux's vfat `quiet` option |
| Boot archive | Nothing | 0555 | `kAccessDenied` |
| PosixFs | Nothing | Its directories 0555, devices and sockets 0666, made text 0444; `/etc`'s fixed files are the system volume's | `kNoCall` for a made name, `kAccessDenied` for a fixed one |
| Namespace | Nothing | `/` and `/Volumes` 0555; a mount point is listed 0755, and its root is the volume's | `kAccessDenied` |
| SMB shares | A file's read-only attribute | As FAT | As FAT; `kAccessDenied` where the server refuses ([smb.md](smb.md#files-on-a-share)) |

A symbolic link is 0777, and `setMode` answers `kInvalid` for one, which `lchmod` reports as
`EOPNOTSUPP`. The host writer ([mkdesktopfs.py](../tools/mkdesktopfs.py)) gives programs 0755,
other files 0644 and directories 0755, whatever the files it is given say, so an image does not
depend on the umask it was built under.

The owner's three bits are checked, by the file system serving the name, so a program speaking
[filesystem.capnp](filesystem.capnp) itself is answered as the C library is:

- **Files.** One whose owner may not write it gives a `File` channel that cannot: `File.map`
  returns no write right, and `setSize` and `allocate` answer `kAccessDenied`. One whose owner may
  not read it gives a channel `File.map` refuses with `kAccessDenied`, while `File.info` still
  describes the file, which is how `stat` reports it; since a file's pages are mapped readable to
  be written, a file its owner may only write cannot be opened at all. Both are decided when the
  channel is made, by `Directory.open`, so a file whose mode changes goes on being read and
  written through what was opened before, as POSIX has it for an open descriptor. The channel
  `Directory.create` returns may read and write whatever mode the file was made with, as POSIX's
  `open(O_CREAT)` gives a writable descriptor to a file it makes read-only: Git makes its objects
  0444 and writes them through that descriptor.
- **Programs.** The Loader starts a program only if its owner may run it: a launch of one without
  the owner's execute bit, or that the Loader cannot map because its owner may not read it, fails
  with `kAccessDenied`, which `posix_spawn` reports as `EACCES`. Libraries need only the read bit.
  Setuid and setgid are kept and never honored.
- **Directories.** One whose owner may not search it (execute) answers every call naming a name in
  it with `kAccessDenied`, and `walk` stops at it; one whose owner may not read it is not listed;
  and one whose owner may not write it takes no new names and gives up none, by creating, linking,
  binding, removing or renaming, from it or into it. These are checked at each call, as POSIX
  checks a directory at each lookup. Removing a file depends on its directory, not on the file.
- `setModified` and `setMode` are refused only by the mount and the channel, besides the search
  bit, since the owner may date and change the mode of what it may not write.
- A server the files are on, an SMB share's or Linux's for its home directory, has rules of its
  own, which no mode here shows. What it refuses is `kAccessDenied` too, and `EACCES`: the C library
  answers `EROFS` only where `Directory.info` or `File.info` says nothing may be written.
- The mount and the [view](#file-views) apply on top: a write needs all three. A mode is reported
  as stored on a read-only volume too, so a copy taken from one keeps the original's mode, and
  `access(W_OK)` answers `EROFS` where the mount or view refuses and `EACCES` where the mode does.

A mode is not a security boundary. Anything that may write a file may change its mode; what a
program can reach is its [file view](#file-views), and what a program written by a sandbox runs
with is [quarantine](../security.md#quarantine)'s to decide. `usePermissions` in
[permissions.cpp](../apps/testsuite/permissions.cpp) checks this on the data volume, in `/tmp` and
on the boot disk's FAT volume, and where modes are fixed.

## Symbolic links

A link is a directory entry of kind `symlink` whose contents are a target path,
stored as given and not resolved, so it may name nothing. `Directory.createLink`
makes one and `Directory.readLink` returns its target with the link's own
attributes. `open` and `openDirectory` refuse a link with `kInvalid`, which is what
sends a walk to `readLink`. `remove`, `rename` and `setModified` act on the link
itself. A target is UTF-8, as names are, and from 1 to `kMaximumLinkLength` (4095)
bytes; see [name.h](../user-include/filesystem/name.h).

Where links can be made:

| File system | Links |
|---|---|
| desktopfs | The target is the object's contents, one block; the image writer makes them too |
| TmpFs | Held in memory, each charged a page against the [limit](#temporary-files) |
| FAT | None; `createLink` answers `kNoCall`, which `symlink()` reports as `EPERM` |
| Namespace, PosixFs, boot archive | Read-only; `/Home`, `/usr` and `/bin` are links the namespace makes, and `/etc/localtime` one PosixFs makes |

There are no hard links: `link()` and `linkat()` fail with `EPERM` on every file system
([sysdeps.cpp](../library/base/mlibc/sysdeps.cpp)).

The [path walker](../library/base-cpp/vfs.cpp) follows links on the client, at most
16 in one walk. An absolute target is walked from the walking process's root, so
it means the same thing in any directory. A relative target's `.` and `..` are
resolved against the directories the walk opened to reach the link; none of those is
a link, so dropping the last of them reaches the link's parent, as POSIX resolves
it, and `..` never climbs above the root. A path's own `..` is resolved differently:
the C library removes it as text before walking, so `link/..` is the directory
holding `link` rather than the parent of its target, as a shell's logical `cd` has
it. A walk cannot return the handle it started from, so a link that leads back to
the root itself, such as one to `/`, fails that walk with `EINVAL`.

In the C library, `stat`, `open`, `chdir` and `access` follow a final link, and
`lstat`, `readlink`, `unlink`, `rename`, `symlink` and `AT_SYMLINK_NOFOLLOW` stop at
it, except that a path written as a directory (ending in `/`, `.` or `..`) always
follows. `open` with `O_NOFOLLOW` fails with `ELOOP` at a link, `O_CREAT | O_EXCL`
counts a link as an existing name, and `O_CREAT` alone through a link to a missing
file creates that file. `rmdir` of a link fails with `ENOTDIR` whatever it leads to.

## Renaming and moving

`Directory.rename` gives a name in the directory it is sent to another name, in that
directory or in the one its `into` channel leads to. The caller holds both
directories, so a move stays capability-relative: nothing names a path, and the
service recognizes `into` as a channel it serves by its peer's object ID
(`ChannelInfo.peerId`). A channel it does not serve, including one to another mount,
is `kBadFile`. libc's `rename()` walks to both parents, answers `EXDEV` itself when
the walks ended on different mounts, and otherwise sends the destination's parent
along whether or not it is the source's, since two paths can reach one directory.

With `replace`, which `rename()` always sets, an existing destination of the same
kind is replaced in the same request, so no other request and no watcher sees it
missing; a non-empty directory is refused. A directory is never moved into itself
or below: [library/filesystem](../library/filesystem/volume.cpp) records the
directory each held directory was opened from, and every directory is opened from
its parent, so it follows those up from the destination. Moves of names into
another directory take a per-volume lock from that check until the format has moved
the name, so two moves cannot together make a loop. A file open across a rename
keeps its pages and follows its new name.

What a volume stopped part way through holds depends on the format:

| File system | Between directories | Replacing an existing name |
|---|---|---|
| desktopfs | One step: a checkpoint has the name in one directory or the other; see [storage](storage.md#transactions-and-free-space) | The same step |
| FAT | The new records are written before the old are deleted, and a moved directory's `..` record last; see [FAT](storage.md#fat) | The destination is removed first, so a crash before the new records are written loses it |
| TmpFs | In memory | In memory |
| PosixFs | Refused with `kAccessDenied` (`EROFS`) | Refused |
| Namespace, boot archive | No `rename`: `kNoCall`, which `rename()` reports as `EXDEV` | None |

`rename()` reports `kBadFile` and `kNoCall` (a file system that cannot move between
directories) as `EXDEV`, which `mv` answers by copying and removing. `kInvalid` is
either the destination being of the other kind, `EISDIR` or `ENOTDIR`, or a
directory moved into itself, `EINVAL`; the C library looks at both names to tell
which. `kNotReady` is `ENOTEMPTY`. The suite's `movesBetweenDirectories`
([moves.cpp](../apps/testsuite/moves.cpp)) checks these on the data volume, in
`/tmp` and on the boot disk's FAT volume, and `watchesDirectories` checks what each
directory's watchers are told.

## Safe saves

A program given one file through the [powerbox](open.md) cannot write a copy beside it and rename
the copy over it, since it holds the file and not its folder; written in place, the file is half
written if the program or the machine stops part way. Two calls fix that:

- **`File.draft`** makes an empty file on the same volume that no directory names, which the
  caller may read and write and which goes once nothing has it, as Linux's `O_TMPFILE` files do: an
  [orphan](#removing-open-files) from the start, with mode 0600 and the folder of the file it is
  beside as the folder repair would put it back in.
- **`File.exchange`** swaps what two files hold, their bytes, length and modification time, in one
  step. Each keeps its name, inode, mode and creation time, so a grant naming the file still names
  it and the file is still the file other programs know; Linux's `RENAME_EXCHANGE` swaps names,
  which moves the identity with them, and this is closer to Windows's `ReplaceFile` and the old
  macOS `exchangedata`. The other file is a File channel the caller holds on the same volume,
  recognized as `Directory.rename` recognizes `into`. Both are written back first, with the grants
  of their pages withdrawn so no store lands in between, and their cached pages are dropped
  after, so every mapping and description reads its file's new contents
  ([volume.cpp](../library/filesystem/volume.cpp), `Volume::State::exchange`).

The C library has them as `fdraft()` and `fexchange()`
([sys/exchange.h](../library/base/mlibc/include/sys/exchange.h)), so a save is:

```c
int draft = fdraft(file);            // beside the file, open for writing
write(draft, bytes, length);
fexchange(file, draft);              // the file holds what was written, the draft what it held
fsync(file);
close(draft);                        // and what the file held goes
```

A stop at any point leaves the file as it was or as saved. On desktopfs the exchange is one step of
the format ([storage.md](storage.md#exchanging-contents)), and `fsync` of the file records the
draft, the exchange and the file's data in one block of the [intent
log](storage.md#the-intent-log), as cheap as syncing an append; `fsync` of the draft itself does
nothing, since nothing names it. Desktopfs alone has them: elsewhere `fdraft()` fails with
`EOPNOTSUPP`, and a program writes the file in place instead, as the
[Editor](../apps/editor/README.md) does. `fexchange()` answers `EXDEV` for files on two volumes,
`EINVAL` for one that is not a regular file or for a file and itself, and `EBADF` for a descriptor
not open for writing.

`useSafeSaves` in the suite saves a file on the data volume through a draft, and checks it keeps
its inode and mode and reads as saved through descriptors opened before and after, that the draft
reads as the file was until it is closed and its space then comes back, that two named files swap,
and the refusals above. `keepsWhatNamesLogged`, in `useFormatting`, saves one so and withdraws the
volume before any commit, and checks the mount afterward reads it as saved.

## Clones

`File.cloneFrom` makes a file hold what another on the same volume holds, sharing the blocks it is
stored in rather than copying them: a clone, which takes the space of its tree's nodes, about one
block in 128 of the file, and no time in proportion to it. A later write to either takes blocks of
its own, as every write does, so the other keeps what it had. What the file held goes, and its
modification time is now; its name, inode and mode are its own. The source is a File channel the
caller holds on the same volume, recognized as `File.exchange` recognizes its other, and both are
written back first; the clone's cached pages are dropped after. Desktopfs alone clones
([storage.md](storage.md#clones)), and not a file nothing names or a compressed one.

The C library has it as `fclone()` ([sys/exchange.h](../library/base/mlibc/include/sys/exchange.h)),
which answers `EXDEV` for files on two volumes and `EOPNOTSUPP` where the file system cannot, for
which a program copies instead. Two copy so:

- **`cp`**, through toybox's `sendfile_len`, which the [port](../ports/toybox/README.md) has try a
  clone first for a whole file copied into an empty one.
- **Files** and the file dialogs, which copy each file through `fclone()`
  ([files.md](../library/ui/files.md#cut-copy-paste-and-delete)).

Where a file cannot be cloned, both have the file system
[copy it](#copying-within-a-file-system), and read and write it themselves where that cannot.

`useClones` in the suite copies a file with `cp` on the data volume, checks it took nearly no space,
that a write to one leaves the other as it was, that each keeps its contents when the other is
removed and their space comes back once both are, and the refusals above; it leaves a cloned pair
for the next run and for `tools/mkdesktopfs.py --check`, which counts what each block's files are
against the shared-block table. `keepsWhatClonesShare`, in `useFormatting`, withdraws the volume
while a removed clone is still open, and checks the space comes back once its source is removed.

## Copying within a file system

`File.copyRange` copies part of one file into another where whatever stores the two can copy
between them, without the bytes coming to this machine and going back, as an SMB server does
([smb.md](smb.md#files-on-a-share)). Unlike a [clone](#clones) it takes time in proportion to what
it copies, so it copies as much as takes a moment, says how much that was, and is asked again for
the rest; whoever asks can show how far a copy has come and stop between two calls. The source is a
File channel the caller holds, on the same volume or on another whose files the format also copies
from (`Volume::copyAlsoFrom` in [volume.h](../user-include/filesystem/volume.h)), as SmbFs does
between the shares of one server. Both files are written back first, under both their write locks,
and the target's cached pages are dropped after. Shares alone copy so; desktopfs, which clones,
answers `kNoCall`.

The C library has it as Linux's and FreeBSD's `copy_file_range()`, which answers `EXDEV` for files
no one file system copies between and `EOPNOTSUPP` where it cannot copy. The bytes are then the
caller's to copy; the C library does not copy them itself, as Linux does for some files. A copy into
a descriptor opened with `O_APPEND` is `EBADF`, and one of a range over itself `EINVAL`, as there.

## Holes

`File.punchHole` frees the space behind whole pages of a file, which then read as zeroes, and
leaves its length as it is, as `fallocate` with `FALLOC_FL_PUNCH_HOLE` does on Linux. The range
must be whole pages, and what lies past the file's last page is ignored, so a range running past
the end frees the last page and stops there.

The volume takes the file's write lock and has the format free the range first, so a refusal
changes nothing. It then withdraws the range's write grants and drops its cached pages, written
back or not, and the next read finds the hole. A store racing the call lands in a page about to be
dropped, or asks for a grant after it and is given new space. A failed writeback waiting to be
retried is written first when it overlaps the range, so its retry cannot land in freed blocks.

- **desktopfs** gives up the range's blocks, and what was placed or set aside for them, as
  shortening a file gives up those past its end. A hole is a pointer with no block, as a file
  grown past its end has, so the [intent log](storage.md#the-intent-log) records one as it does
  any pointer, and an `fsync` after punching keeps the hole. A sealed volume, a snapshot and a
  compressed file make no holes: the first two answer `kNoCall`, the last `kInvalid`.
- **tmpfs** frees the pages' memory. Its limit counts lengths, so a hole gives none of it back.
- **Other file systems** answer `kNoCall`.

A file something runs a program or library from answers `kBusy`, as when shortening it. The C
library has no call for it: mlibc's Linux options, which declare `fallocate`, are off.

`sharesFiles` in the suite punches pages written back and pages not yet, and the part of the last
page past the end, on the user volume and in `/tmp`, checks what reads back and that the length
stays, and checks the boot disk's FAT volume answers `kNoCall` and changes nothing.
`desktopfs-crashpoints` punches among its random steps
([crash points](../fuzzing.md#desktopfs-crash-points)).

## Allocated size

Each entry reports two sizes: its length (`size`) and how much of the volume its data takes
(`allocated`), which `DirectoryEntry`, `File.info` and `File.map` carry and the published
`FileState` keeps current for open descriptions. `stat` reports the second as `st_blocks`, in
512-byte units, so `du` and `ls -s` count it and `ls -l` the length. A file with holes takes less
than its length, such as a virtual machine's disk, a terabyte long and mostly holes.

- **desktopfs** reports the blocks the file holds, its holes not counted, which its header
  records ([allocated blocks](storage.md#allocated-blocks)). A write into a hole counts once it
  is written back. A compressed file reports the blocks its compressed bytes take.
- **FAT** reports its length in whole clusters. It has no holes.
- **tmpfs** reports its length in whole pages, as its limit counts it, holes included.
- **SMB shares** report the server's allocation size from the last listing.
- **Linux's home directory** reports the length, since the agent does not give an allocated size.
- **The boot archive** reports the length, and made files in `/etc` and `/dev` their length in
  whole pages.

Directories, and the namespace's own links and mount points, report zero. The Files preview of a
file shows what it takes on disk beside its length where the first is less and reads differently
([previews](../library/ui/files.md#previews)).

## Watching directories

`Directory.watch(seen)` answers with the changes to one directory's names after the
first `seen` of them, and waits when there are none yet. `Directory.info` reports the
current count, so a caller reads the count, then reads what it cares about, then
watches from that count without missing a change in between. The shape is the one
the Power, ACPI and volume watches have: one outstanding call per watcher, asked
again as soon as it is answered.

A change names an entry and says it was `added`, `removed` or `changed`. The caller
looks at the name again to learn what it holds now. In
[library/filesystem](../library/filesystem/volume.cpp) the operations report:

| Operation | Reported |
|---|---|
| `Directory.create` | `added` |
| `Directory.remove` | `removed` |
| `Directory.rename` | `removed` for the old name, then `added` for the new one, or `changed` when it replaced an existing name; a [move](#renaming-and-moving) reports the first to the directory it left and the second to the one it entered |
| `Directory.setModified`, `File.setSize` | `changed` |
| `File.allocate` without `store` that grew the file, which is `posix_fallocate` | `changed` |
| `File.reported` or `File.stored`, the file system finding a range reported stored where it shows the length, or a `File` channel closing, that showed more of the file | `changed` |
| Writeback that collected dirty pages | `changed` |

A `write()` that grows a file is reported once its bytes are stored and
[shown](#libc-descriptors-and-concurrency), by the `File.reported` that follows its copy.
Any other write, and a store through a mapping, is reported when its pages are
collected, not when the write is granted, which comes before the bytes are stored.
Collection happens on `File.flush`, which libc's `fsync` and the last `close` of a
written file reach, on `FileSystem.flush`, and on the writeback timer about five
seconds after the first write. A report from the timer is not ordered after the
writer's copy: a write still being copied when it fires is reported before all of
its bytes are there. A truncating editor produces a `changed` for the truncation and
another once its writes are collected; a reader woken by the first can see a short
file.

Each directory keeps its 32 most recent changes. Consecutive repeats of one change
to one name are merged. A watcher further behind than that receives
`complete = false` and has to re-read everything. So does one passing a count
higher than the directory's: a count starts at zero when the service first opens the
directory, so a count from before a service restart can be ahead of it.

Watches are not recursive. A watcher learns nothing about the directories above
the one it watches, including one being renamed. A watch fails with `kNotFound`
when its directory is removed and `kCanceled` when the volume is withdrawn. A
parked watch is resumed without an answer when its caller's channel closes, so an
exited watcher leaves nothing waiting. The namespace's own directories report mount
points and the `/Home` link appearing and going. ArchiveFs answers `kNoCall`,
because the boot archive never changes.

### Following a path

[`vfs::PathWatch`](../user-include/base/pathwatch.h) in libbase-cpp follows one
path from the process's root. It watches the directory holding the path's last
component and calls back for changes that name it. When that directory or one above
it is missing, it watches the deepest directory that exists for the next component,
and walks again when that appears. It calls back once as it starts, whether or not
the path is there, and once each time it starts watching the last component's
directory after that, so a caller that reads the path in the callback cannot miss an
earlier change, its removal included. A removed directory sends it back up the path
to wait, and it calls back once it is waiting there. It gets its own root channel
from `vfs::openRoot` and runs on the caller's executor.

`PathWatch::Scope::kContents` follows the directory a path names rather than one name: it watches
that directory itself and calls back as it starts, for a change to any name in it, when it starts
watching it, and when it is removed, after which it waits for the path to come back as above. The
file browser uses it to follow the folder it shows; see
[library/ui/files.md](../library/ui/files.md#following-the-folder).

A `settle` delay makes one callback out of a change made in several steps, such as
a truncation followed by a write. After the delay it reads the directory's count
again, so changes during the delay produce no second callback. Symlinks along the
path are followed when it is walked. Changing a link, or renaming a directory above
the watched one, is not noticed until the watched directory itself reports
something.

## Temporary files

`/tmp` is held in memory by [TmpFs](tmpfs/tmpfs.cpp), so nothing written there
reaches a disk, and nothing survives a restart. Production sets `TMPDIR=/tmp`, and
mlibc's `tmpfile` and `tmpnam` use `/tmp` regardless.

A file is an anonymous pageset and a directory is a list in the service. `File.map`
hands out the pageset like any other file's, so programs read and write it through
their mappings and TmpFs never sees the bytes. There is no pager: a page is produced
zeroed on its first touch and needs no write grant, so `File.allocate` only grows the
file, and `File.flush` has nothing to write and only reports the file changed to
watchers of its directory. With nothing to collect, a write within the length and a
store through a mapping are reported only when flushed. Directory watching otherwise
follows the table above, and a write that grows a file is reported by `File.reported`
as on a volume.
Under memory pressure the pages are compressed like other anonymous memory; with no
swap, they are never written out.

A [private /tmp](#private-tmp) is another tree in the same program and limit.

TmpFs is not in the boot archive, since nothing needs it to mount a volume. VFS
publishes `/tmp` when it assembles the namespace and opens `filesystem.tmpfs` from
the system volume the first time something reaches `/tmp` or asks for its free
space. Until then `Vfs.flush` counts it as flushed without starting it; afterwards
asking it succeeds with nothing to write.

Each file is charged to the program that created it: Vfs mounts `/tmp` for each caller
with the payer of the caller's connection (`FileSystem.mount`), and TmpFs passes the
charge for every file made through that root to it, so the program filling `/tmp` is
what its page limit and the out-of-memory killer count
([charging a service's clients](../kernel/memory/memory.md#charging-a-services-clients)).
A named file outlives its creator, and is then charged to TmpFs again, unless another
program maps it. Ending its creator does not free it, so TmpFs also limits the sum of
its files' lengths, each rounded up to a page, to half the machine's memory as
`systemMemoryInfo` reports it at startup. A length past the limit fails with
`kNoMemory`, which `write` and `ftruncate` report as ENOSPC. The limit counts lengths,
not touched pages, so a sparse file costs its whole length. `useTemporaryFiles` checks
that a file's pages are charged to the program that made it and leave with the file.

Removing a name does not free the file while anything holds it open, as
[on a volume](#removing-open-files) and as `tmpfile` relies on, but TmpFs needs no
orphans or signals for it: a node is shared between the directory and each `File`
channel, and the anonymous pageset lives as long as any handle or mapping does. A
descriptor's `File` channel keeps the file, and the limit counts it, until the
descriptor closes. A mapping made with `mmap` outlives its descriptor and keeps the
pages alone, which the limit no longer counts.

Shrinking a file zeroes the rest of its new last page and frees every page past it
with `pagesetDiscard`. A mapping made while the file was longer can still store past
the new end afterwards, since nothing revokes it, and those bytes reappear if the file
grows over them again.

Names are UTF-8 and matched ignoring case, as on the volumes (see
[storage](storage.md)), and are at most 255 bytes. A file's or directory's whole mode is kept,
and the root of each tree is 01777 ([permissions](#permissions)).
A mount asking for read-only access makes the whole file system read-only, as for a
volume.

## POSIX names

POSIX programs look for some things at fixed paths that this system keeps elsewhere:
devices it reaches by opening services, settings that services hold, and programs. Four
names at the root give them those paths:

| Path | What it is |
|---|---|
| `/dev` | [Devices](#devices), served by [PosixFs](posixfs/posixfs.cpp) as its `dev` source |
| `/etc` | [Settings files](#settings-files), served by PosixFs as its `etc` source |
| `/usr` | A link the namespace makes to `/Desktop/Data/Posix/usr`, fixed files on the system volume: `share/zoneinfo` is a link to the installed [zones](time.md#the-database), `lib/python3.15` one to [Python's library](../ports/python/README.md#configuration-and-standard-library), and `bin` one to `/Desktop/Tools` |
| `/bin` | A link the namespace makes to `/Desktop/Tools`, so `/bin/sh` is the [system's sh](../ports/zsh/README.md#sh) |

The Loader starts a program named under `/bin` or `/usr/bin` as the one under `/Desktop/Tools`,
with its declaration, rather than as a program outside the system's directories; see
[interpreter lines](../library/loader.md#interpreter-lines).

As with `/tmp`, VFS publishes `/dev` and `/etc` at assembly and opens
`filesystem.posix` from the system volume the first time something reaches either,
so PosixFs is not in the boot archive. `/etc` is mounted read-only; `/dev` is not, so
its devices can be written. Neither takes new files, and neither is
watchable: `Directory.watch` answers `kNoCall`, since a generated name changes without
anything being written. Names are matched ignoring case, as on the volumes.

### Devices

`/dev` is one directory, holding the devices `null`, `zero` and `urandom`, the
[service sockets](local-sockets.md#service-sockets) `ssh-agent` and `docker`, and the
[sockets](local-sockets.md#application-sockets) that installed applications listen on now. A device there is of kind
`stream`, and opening it returns a
[Stream](terminal/terminal.capnp) channel rather than a File, which `Directory.open`
says with its `stream` result. There are no device numbers: what a device does is
decided by the service that answered the open, so nothing else needs to know which
device a name is.

| Name | Reading | Writing |
|---|---|---|
| `null` | ends at once | discarded |
| `zero` | zero bytes | discarded |
| `urandom` | bytes from the kernel's generator, as `getentropy` reads it (see [random.md](../kernel/random.md)) | discarded, not mixed into the generator |

The C library opens a device as a descriptor of its own. Reads and writes are messages
to PosixFs, a read of at most 32 KB each, and a read is waited for without the table
lock as a standard stream's is. `stat` reports a character device, `isatty` says no,
seeking is `ESPIPE`, `mmap` is `ENODEV` and `ftruncate` is `EINVAL`; `O_TRUNC` and
`O_APPEND` are ignored, so `> /dev/null` works. A device has no readiness event, so
`poll` finds it always ready. Passed to another process, over a
[local socket](local-sockets.md#what-can-be-passed) or as a child's standard stream by
`posix_spawn` or a shell redirection, a device is a `Stream` channel of the receiver's own
(`Stream.clone`), so a child's writes to `/dev/null` go to PosixFs and not through its parent.
`Directory.setModified` on a device is accepted and kept until PosixFs exits.

### Settings files

`/etc` holds two kinds of name. PosixFs makes some from a service's state each time
one is opened or read, so they are never stale and nothing has to follow the service
for changes. Every other name is forwarded to `/Desktop/Data/Posix/etc` on the system
volume, so fixed files are ordinary files sealed with the system, and an open returns
DesktopFs's own File channel. A made name hides a fixed one of the same name.

| Name | Kind | Contents |
|---|---|---|
| `localtime` | made link | `/usr/share/zoneinfo/<zone>`, the zone the [Time service](time.md#the-systems-zone) publishes |
| `timezone` | made file | That zone's name on a line, as Debian writes it |
| `hostname` | made file | The [host name](network.md#the-host-name) the Time service publishes, on a line |
| `resolv.conf` | made file | A `nameserver` line for each DNS server the [network service](network.md#name-resolution) asks on port 53 about names in no [tunnel's domain](network.md#names-in-tunnels), and a `search` line for the search domains they are asked about |
| `mtab` | made file | The namespace's mounts, as `Vfs.mounts` lists them, in the format of Linux's `/proc/mounts`; toybox finds a file's mount through it |
| `passwd`, `group` | made file | The one user and its group, named for the [user name](storage.md#the-user-name) the Time service publishes, in the lines the C library makes its user database from (`library/base/mlibc/users.cpp`) |
| `shells` | fixed | zsh, for `getusershell` |
| `hosts` | fixed | `localhost`, for resolvers other than the network service's, which answers for it itself |
| `services`, `protocols` | fixed | Common ports and protocol numbers, for `getservbyname`, `getprotobyname` and `getaddrinfo` given a service name |
| `os-release` | fixed | The system's name and [version](../building.md#releases), as `uname` gives them |
| `ssl` | fixed link | `/Desktop/Data/ssl`, the [OpenSSL](../ports/openssl/README.md) trust store |

`localtime` names the zone under `/usr/share/zoneinfo` rather than
`/Desktop/Data/Zoneinfo`, where it is installed, because ICU and Rust's
`iana-time-zone` take a zone's name from that link only when it is under a directory
they know. The C library does not read `/etc/localtime`; it maps the Time service's
page directly. A made file is a snapshot taken at the open, in pages of its own, and
its modification time is when its contents last came out different, so a program that
rereads a file when its time moves sees each change.

The paths the C library and the ports already use are not changed: OpenSSL and curl
read `/Desktop/Data/ssl`, Python's `zoneinfo` and libc++ `/Desktop/Data/Zoneinfo`.
The names here are for programs that hard-code the POSIX paths.

## Removing open files

Removing a file's name does not take the file from whoever has it, as POSIX `unlink`
requires: an open descriptor goes on reading, writing and growing it, a mapping goes
on showing it, and its storage is freed only once nothing can reach it. The name is
free at once, so a new file can take it, and `rename` over a file someone has open
replaces the name while the holder keeps the old file, which is how programs save a
file safely. This holds on every writable mount; `/tmp` does it its own way, below.

On a volume, [library/filesystem](../library/filesystem/volume.cpp) removes every
regular file by asking the format to make it an orphan (`Format::orphan`): the name
goes, and the storage stays under an inode the format chooses. The cached copy, if
the file is open, is marked an orphan and goes on being read and written through
`Format::extent` and a `Place` with no name. Directories and symbolic links are
removed outright. An orphan is released (`Format::release`) once nothing can reach
its pages:

- no `File` channel to it has a caller, since one could map it again; a channel its
  caller has closed counts as gone before the service notices, because a program
  closes a file and then removes it and the two channels are read independently;
- and the kernel reports its pageset `kSignalUnused`: no handle but the volume's
  own and no mapping holds it, including a handle on its way in a message (see
  [Pageset holds](../kernel/object/signals.md#pageset-holds)).

A file nothing has open is released before `Directory.remove` answers, so its space
is back when `unlink` returns, as for a file never opened. Otherwise the volume
waits on the signal and releases the file when it fires, dropping its dirty pages
rather than writing them, since nothing can read them again. The C library closes
the description it looks a name up with before asking for the removal, so the
lookup is not itself a holder.

Nothing on the volume records an orphan. A volume stopped before an orphan is
released has no trace of the name; what becomes of its storage depends on the format
(see [storage.md](storage.md#removed-open-files)). A withdrawn volume releases
nothing, since its device has gone.

## Changing one name at once

Callers that make, rename or remove the same name in a directory at once take turns, so
each sees what the one before it left. Of several opening one name with
`O_CREAT | O_EXCL`, one gets the file and the others fail with `EEXIST`, which is what a
program using a lock file relies on; `mkdir` and `symlink` do the same. Of several
removing a name one succeeds and the others fail with `ENOENT`, and several renaming files
to one name all succeed, the last one's file keeping it.

On a volume, a change looks the name up in the directory's entries and then waits for the
format, so [library/filesystem](../library/filesystem/volume.cpp) has it claim the name
first (`Volume::State::claim`) and keep it until it answers. A rename claims both its
names. Changes to different names do not wait for each other there, though a format may
make them one at a time. Opening a name claims nothing: it finds the entry until the
format has removed the name, and from then on does not. TmpFs changes a name without
suspending, so it needs no claims.

Claims are between callers of one volume. A share's server decides between them and other
machines, and making a name another machine made first fails with `EIO` until the
directory is listed again.

## Reverse mappings and lock order

Pagesets track mapping reservations separately from their page slots. Registrations
are per reservation because its spans can split and move. A stale registration for
a reservation that no longer maps an offset is harmless. A registration is removed
when the reservation is destroyed or when freeing a range leaves no span in it
showing the pageset; it is also what makes a reservation hold a pager-backed
pageset (see [Pageset holds](../kernel/object/signals.md#pageset-holds)).

A reverse-map walk copies referenced mappers under the list lock, releases that lock,
and then takes each address space's region lock. It must never retain the reverse-map
lock while acquiring a region lock. Allocation for the snapshot occurs outside the
spinlock.

Revocation matches the physical frame, not just the offset: a concurrent fault may
have installed a different frame at the same offset. Reclamation removes the old
frame from its slot before revoking translations and freeing it. A concurrent fault
can fetch a replacement; there is no separate reclaim-wait state.

The reclaim cursor rotates through slots and passes over pages
[in use](../kernel/memory/memory.md#pages-in-use) while it can. Ordinary anonymous contents
cannot be discarded; volatile contents can be, and other anonymous pages can be compressed.
See [memory.md](../kernel/memory/memory.md).

## Writes and durability

A supplied file page initially maps read-only. The first write sends a pager write
request so the format can allocate backing storage or refuse the operation before the
mapping becomes writable. Grants and dirty state are tracked per page. A refused store
faults, so `write()` does not rely on it: it calls `File.allocate`, which grows the
file, allocates the range, supplies the whole pages past the old end as zeroes and
grants its cached pages, and maps a refusal to ENOSPC before copying anything. A write
of more than 1 MB is allocated whole, so it still fails before anything is copied, but
its pages are supplied and granted 1 MB at a time, and `write()` asks for each part once
it has copied the one before (`rest` and `more` in
[filesystem.capnp](filesystem.capnp)). A [format without a
device](#formats-without-a-device) sets no space aside, so there a full volume is
reported as the file is written back. `posix_fallocate` makes the same call without the
copy, so later writes to the range cannot fail for space; it grants nothing, and never
shortens a file. See [storage.md](storage.md#transactions-and-free-space).

`write()` then has the kernel copy the bytes in with `pagesetWrite`, rather than storing
through its mapping. The call resolves each page as a store's faults would, asking the
pager for it and for permission to write it and waiting for each, but returns a refusal
instead of faulting. That is what makes a write safe from other descriptions: one, in
any process, can shorten the file between `File.allocate` and the copy, and the volume
then refuses the pages past the new end, which a store would have taken as a fault
ending the process. On that refusal, `kOutOfBounds`, `write()` allocates the whole range
again, which grows the file back over it, and copies it again whole, so the write lands
as if made just after the file was shortened, as on Linux, where a write and a truncation
take turns. It gives up with `EIO` after eight tries. A copy into a page that collection
has just taken asks for a new grant, since the kernel copies only into a page it holds
granted and dirty under the pageset's lock, the lock collection takes the grant back
under. A store through a `MAP_SHARED` mapping past the file's end still faults, as POSIX
has it.

`pagerCollectPages` copies dirty pages into the pager's staging pageset and returns
a bitmask of collected pages. For each dirty page, collection takes back its grant,
write-protects its mappings, copies its contents and then marks it clean. A write after
protection faults and dirties the page again. The pager can then issue block writes
without mapping its own paged file.

A collected page is clean, so reclamation may drop it before its bytes reach the volume,
and the volume would then give what the page held before. So the filesystem lays what it
has collected and not finished writing over whatever it reads for a file's pages, and
reads again if a page it is reading is collected meanwhile. The same goes for a run whose
write failed.

The filesystem retains grants for clean pages in a collected run, unless it is [holding
writers back](#holding-writers-back): those pages can still be written without another
pager request, even after their dirty neighbors have been flushed. A collection that
fails part way, as when no page can be had for a copy, still returns the bitmask of what
it copied, and leaves the rest dirty, so no page becomes clean without reaching the
filesystem. Writeback collects only the runs the filesystem has recorded, so when a
length change drops a run, `pagerRevokeWrites` first withdraws the grants of its clean
pages. Their next write asks again, as a collected page's does; dirty pages keep their
grants until the writeback that follows collects them. Writeback keeps a copy of a
collected run if its block write fails, and retries that copy before newer writes to the
same file. The collected pages are not granted again, so a store to one asks the format
for a block first; see [storage.md](storage.md#transactions-and-free-space). A failed
`File.flush` reports the error; the next flush or timer pass can retry it. Writeback,
write grants and size changes on one file are serialized so a size change cannot free
blocks under an outstanding writeback. A pass over a file lets the others in after every
1 MB, or every 2 MB on a share, where [that much is stored at
once](#formats-without-a-device). It writes what the file held when it started, so it
ends however fast a program goes on writing.

The kernel does not initiate writeback. Dirty pages are skipped during reclamation;
the filesystem flushes on explicit requests, on its timer, and when it holds
[too much](#holding-writers-back). The timer starts with a
volume's first change, a write or a name made, removed or renamed, so a name change
alone reaches the device within about five seconds, the timer's interval. Device
flushes provide the ordering required by a format's commit protocol.

Explicit requests exist at three scopes:

- **One file.** `File.flush` writes the file's dirty pages back and, with
  `durable`, which `fsync` and `fdatasync` ask, has the format make the file durable
  (`Format::sync`): its contents, length and time. The default commits and then has
  the device flush its cache. desktopfs answers at once for a file its last finished
  commit already holds, since a commit ends with the device's barrier, and otherwise
  writes a record to its intent log, or where no record can say what changed, commits;
  see [storage.md](storage.md#flush-cost). `Directory.flush`, which `fsync`
  on a directory asks, does the same for the directory's names, so a program that
  renames a file into place and syncs the directory has the rename on the device.
  The namespace's own directories store nothing, and answer `kNotFound`, which
  `fsync` takes as done.
- **One volume.** `FileSystem.flush`: every open file's dirty pages, the format's
  commit, then one device barrier rather than one per file. A read-only mount
  succeeds with nothing to do.
- **Every volume.** `Vfs.flush`, which only the namespace can answer because only it
  holds the mount table. It counts the mounts that would not go rather than
  stopping at the first. `sync()` asks it, and so does the shutdown sequence in
  [power.md](power.md).

`FileSystem.unmount` is not a flush. It is a surprise removal: cached pages are
revoked rather than written back, because a device that has already gone cannot
take them. A volume being stopped rather than pulled is flushed first.

Closing the last writable descriptor of a file written through it writes its pages
back, without `durable`, and reports a writeback error from `close()` after
releasing the descriptor. It commits nothing: the writeback timer does, within its
interval, as Linux leaves a closed file to its own writeback. An explicit `fsync()`
reports the same failure while leaving the descriptor open for a later retry.

### Holding writers back

A program can write to memory far faster than a disk or a server takes what it writes,
and a dirty page cannot be reclaimed. So a volume holds only so much unwritten, and a
program that would add more waits. [unwritten.h](../library/filesystem/unwritten.h) holds
the limits and the arithmetic, and `Volume::State::enter` in
[volume.cpp](../library/filesystem/volume.cpp) applies them.

| Held unwritten | What happens |
|---|---|
| All volumes: a fifth of the memory available or dirty, at most 1 GB | A volume holding more than its share waits |
| One volume: half of that | Its writers wait |
| One volume: half of its limit | It writes back at once rather than at the timer, and its writers slow down |
| One volume: its share, a quarter of its limit, at most 32 MB | Below this it never waits for other volumes |

At critical [memory pressure](../kernel/memory/memory.md#volatile-memory-and-pressure) a
volume's limit is the least it ever is, 4 MB.

- **What counts.** A volume counts the pages it has granted, since a granted page can become
  dirty without asking. That is at least what is dirty. What all volumes hold is the kernel's
  own count of dirty pages (`SystemMemoryInfo.dirtyPages`), since each file system is a
  process of its own.
- **Where a writer waits.** `write()` waits in `File.allocate`, and a store through `mmap` in
  the fault that asks for its page. Both wait before taking the file's write lock, which
  writeback needs to clean the pages they wait for.
- **Slowing down.** Past half the limit each write waits a little, longer the nearer the volume
  is to its limit, as in ZFS. The wait follows the speed the volume was measured writing at, so a
  steady writer settles at that speed about halfway between the two. A wait too short for a timer
  is added to the next. A file with less than 1 MB unwritten is not slowed, only stopped at the
  limit, so saving something small does not wait behind a large copy.
- **Writing back.** The files holding the most go first, until the volume is a fifth under where
  that started. Clean pages lose their grants too, since they count, and a store to one asks
  again. The format still has what it set aside for them.
- **The share.** A slow volume holding all there may be does not stop a fast one. It also keeps
  volumes that lead to each other from waiting in a circle: Linux's files are written back through
  Linux, whose own disk is a file on the user volume.
- **When nothing can be written.** A volume at its limit whose writeback fails refuses the write:
  EIO from `write()`, and a fault for a store through `mmap`. Each new write tries the writeback
  again.

`/tmp` holds its files in memory and has no writeback; its [size limit](#temporary-files) bounds
it instead.

### Lengths and mappings

`File.setSize` controls byte length independently of page-sized write grants.
`pagesetResize` grows backing capacity but does not enlarge existing mappings.
Truncation discards obsolete cached data and clears tail bytes so regrowth does not
expose old contents. Newly allocated storage must be initialized before exposure.

A file something runs a program or library from cannot be mapped writable or shortened
until it ends, and one mapped writable cannot be run: see
[code files](../library/loader.md#code-files). A volume shortening a file holds a writable
mapping of its pages for the length of the change, which the kernel refuses while the file
runs, and answers `kBusy`.

Read-only mounts refuse mutation operations and return pageset handles without
write rights. Format-level read-only state, such as a sealed desktopfs volume,
cannot be widened by a caller's mount request.

### Modification times

A file's modification time is when the volume last heard of a write to it, to the
second, chosen to cost no more requests than writing already makes
([volume.cpp](../library/filesystem/volume.cpp)):

- `File.allocate` for a store, which every `write()` makes, dates the file, as does a
  write fault and a length change.
- A store to a page already granted asks nothing. One to a page granted since before
  the last writeback is dated by the writeback that collects it, up to a flush interval
  late. Stores between a dated write and the next writeback keep that write's time, so
  repeated stores through a mapping do not each move it.
- The volume dates a file at most once a second, so a stream of small writes costs the
  format one update a second rather than one per write.
- `Directory.setModified`, which `utimensat` reaches, writes an open file back before
  setting the time, so stores made before it cannot move the time afterward.

tmpfs dates every `File.allocate`, but its pages have no pager, so a store through a
mapping there leaves the time as it was.

## libc descriptors and concurrency

`libbase` declares `FileOperations`; `libbase-cpp` installs the implementation.
Programs without it receive unsupported-operation errors for file facilities.
Regular-file reads copy out of the file's mapping and writes copy in with
`pagesetWrite` ([writes and durability](#writes-and-durability)), seeking updates an
offset, and `fsync` requests a durable `File.flush`, on any descriptor, read-only or with nothing
written through it, since what another description wrote is the file's too, or `Directory.flush`
on a directory's. Closing asks only for writing back, and only when the description wrote
something or lent its pages for writing. `pread` and `pwrite` (`readAt` and `writeAt`) copy at an
offset under the description's lock and leave its position alone, `pwrite` even
with `O_APPEND`; only files, memory descriptors and [memory files](#memory-files) have
offsets, and the rest fail with `ESPIPE`. `MAP_SHARED` maps the file pageset; `MAP_PRIVATE` uses
copy-on-write. `msync` with `MS_SYNC` requests `File.flush` for the file behind each writable
shared mapping in its range, as `fsync` would, which writes the whole file: the C library keeps a
hidden duplicate of the descriptor each such mapping was made from, so it can, however the
program's own descriptors change. `MS_ASYNC` and `MS_INVALIDATE` change nothing, since writeback's
timer already collects what a mapping stored and every mapping of a file shows its one set of
pages, and a range with nothing mapped is not refused with `ENOMEM`. Standard streams are ordinary descriptor entries and return their
actual kind through `fstat` and terminal queries. Each `Stream` message carries at
most 32 KB, under the kernel's 64 KB channel message limit: a larger blocking write
is sent as several messages, ending early only if the stream takes less than it was
given, and a read asks for at most that much.

Every descriptor on a regular file keeps its `File` channel. The pages are shared, so
what one description writes another reads at once, but the length is the file
system's. A writable file system publishes each open file's length and modification
time in a page of their own, `File.map`'s `state`, which every description of the
file maps read-only (`FileState` in
[state.h](../user-include/filesystem/state.h)): the file system rewrites it under a
sequence count whenever either changes, before it replies to the request that changed
them. Every read and `pread` reads it, a few loads, so after another description, in
any process, shortens a file, a read stops at the new end, and `fstat`, `lseek` with
`SEEK_END` and `fcntl` locks relative to the end take the length from it without a
message, unless a write holds a range of the file (below). The volume library and tmpfs publish, holding the page while a `File` channel
to the file is open; a read-only file has no page, since its length cannot change. A file system that gives no page leaves a description asking
with `File.info` where a stale length would give a wrong answer, at those calls and a
read reaching past the length it knew, but not at a read within it. See
`Files::refresh` in [files.cpp](../library/base-cpp/files.cpp).

An `O_APPEND` write leaves choosing where it goes to the file system: `File.allocate`
with `append` reserves the bytes at the file's end in one step, under the lock every
change to the length takes, so appends from any number of descriptions, in any
processes, land one after another and never on the same bytes. `writev` is one
write, and so one append, whenever its vectors fit in memory together.

A write that grows a file is not shown to other descriptions until its bytes are
there, so a reader never finds zeroes where an append goes. `File.allocate` with
`store` holds growth past what is shown back from the published length, `File.info`
and `File.map`, and `write()` reports the range stored once it has copied it, without
waiting for a second answer (see [Write throughput](storage.md#write-throughput)): it
stores the range's generation in a page of its channel's own, which the file system
gives with the first range it holds for the channel, and sends a one-way
`File.reported`. The file system looks at the page when that arrives, and before it
shows the length at all: answering `File.info` and `File.map`, taking another
`File.allocate`, and writing the file back. In between, the published length counts
the ranges held as `pending`, and a description wanting more of the file than the
length shown, a read reaching past it, `fstat`, `lseek` with `SEEK_END` or a lock
relative to the end, asks with `File.info`, which is shown every range reported, so a
write is there for any read that starts after it returns. A read within the length
shown asks nothing. A file system that gives no page has `write()` confirm the range
with `File.stored` instead, a second round trip. The length shown stops where the
first range still held starts, so an append is shown once every append before it is
stored too; see `ShownLength` and `StoredReports` in
[state.h](../user-include/filesystem/state.h). The writing description has the whole
length at once. The suite's `sharesFiles`
([sharedfiles.cpp](../apps/testsuite/sharedfiles.cpp)) checks, on each file system it
runs on, that a reader's `fstat` and `pread` find a write as soon as `pwrite` returns,
and takes the protocol a step at a time: a range reported in the page alone is shown
to a channel that asks, and is published as pending until then. Closing a `File` channel shows what
it held, stored or not, so a writer that ends mid-write leaves what it copied; a
length set with `ftruncate` is shown whole. A directory listing gives the whole
length, held or not. A write within the shown length goes straight into the shared
pages, so a reader racing it can see part of it.

A descriptor can also hold a kernel handle; see [handle descriptors](#handle-descriptors).

Descriptor numbers name open file descriptions, which `open` creates and `dup`
shares, as POSIX has it. A file's description passed to another process, over a
[local socket](local-sockets.md#what-can-be-passed) or to a child by
[posix_spawn](../library/README.md#the-c-library), becomes a description in each process
holding it, each on a `File` channel of its own (`File.clone`), which share the position: the
first pass moves it into a page of its own, which each holder maps and which travels with the
file as a second handle. So a child given a file as its standard output moves the position its
parent and the parent's other children use, and a shell's `{ a; b } > file` writes `b`'s output
after `a`'s, as on Linux, where they hold one description. A read or write takes its bytes from
the position with an atomic exchange before copying them, so two holders reading or writing at
once take different bytes, as Linux's position lock has it, and a write that fails gives its
bytes back unless the position has moved on since. The rest is each holder's own: its locks,
and whether it wrote anything for closing to write back. Any thread may use any descriptor, and no lock is held
across a message, a wait or a copy into or out of a file, so a thread blocked on a
stream, a pipe, a socket, a page fault or a slow service holds up no other
thread's descriptors. Four kinds of lock divide the state; see `Files` in
[files.cpp](../library/base-cpp/files.cpp):

- The table lock covers only the numbers: finding what one names, placing,
  duplicating and closing. An operation finds its description under it and
  works on it after releasing it, so a description closed meanwhile lives until
  that operation is done. The last descriptor closed on a file writes it back.
- Each description synchronizes itself. A file's lock covers its position,
  length, mapping and dirty state, and is held for the copy into or out of its
  pages and for the call that allocates or sets the length, so duplicates sharing a
  position see whole reads and writes; directory and memory descriptors have
  one too. A pipe end has the locks in its shared pages, devices and network sockets are blocking
  clients, and a local socket makes only system calls on its channel.
- The connection lock covers reaching the namespace, the terminal and each
  standard stream the first time, and what is asked of a stream once (whether
  it is a terminal, its readiness event). The connections are never destroyed,
  so a reached client is used without it.
- The working directory has its own lock.

None is taken while another is held.

Every connection the table holds, to the namespace, the terminal, the standard
streams, devices, files and network sockets, is a [blocking RPC
client](../library/executor.md#blocking-calls), so a message is a `channelCall`
on whichever thread needs it and the table has no executor. A stream read is a
call the service holds until input arrives; writes and mode queries on the same
stream from other threads proceed meanwhile. Pipes, and network sockets' sends,
receives and waits for a connection, use shared memory and an event (see
[Pipes](#pipes) and [Sockets](network.md#sockets)), and a local socket waits on its
channel (see [local sockets](local-sockets.md#connections)).

The suite's descriptor benchmark (`benchmarkDescriptors` in
[descriptors.cpp](../apps/testsuite/descriptors.cpp)) logs how three workloads
scale from one thread to four, each thread on descriptors of its own, beside a
reference that copies the same 16 KB from memory of the thread's own and
touches no descriptor:

```sh
tools/run.py test aarch64 --headless
grep "Descriptor benchmark" out/aarch64/test/run.log
```

Measured 2026-10-10 on test builds under QEMU TCG with 4 processors on an Apple
M1 Pro, one run per row; the ratio is the rate from four threads over the rate
from one:

| Build | Architecture | Memory copies | File reads | Stats | Device writes |
|---|---|---|---|---|---|
| One table lock and one shared executor | aarch64 | — | 0.21x | 0.89x | 0.62x |
| Blocking clients, table lock held across calls | aarch64 | — | 0.66x | 0.86x | 0.64x |
| Blocking clients, table lock held across calls | x86_64 | — | 0.42x | 0.92x | 0.62x |
| Table lock for numbers only | aarch64 | 0.68x | 0.67x | 1.74x | 2.00x |
| Table lock for numbers only | x86_64 | 3.07x | 2.29x | 2.68x | 2.47x |

The aarch64 guest's copies do not scale under TCG, which bounds what its
CPU-bound workloads can show; its file reads matched the reference. On x86_64
the reference reached 3.07x and file reads 2.29x. Stats and device writes scale
because each thread mostly waits for a service and the waits overlap. A spin lock
in place of the table mutex measured the same on aarch64, where nothing CPU-bound
scales, so whether the table lock taken once per read accounts for the x86_64 gap
is not known.

The descriptor table answers `/dev/tty` and `/dev/console` itself, before walking:
they open the terminal the process was started with, as a stream descriptor like
descriptor zero, or fail with `ENXIO` without one. They are not names in the
[device file system](#devices), which serves every process alike and so cannot know
whose terminal is meant. See `Files::openAt` in [files.cpp](../library/base-cpp/files.cpp).

`fcntl(F_SETFL)` changes only `O_NONBLOCK`, and only on sockets, pipe ends,
[event counters](#event-counters) and standard streams; other descriptors accept and
ignore it. A nonblocking standard
stream's read fails with `EAGAIN` when its [readiness](#readiness-and-poll) event
says nothing is buffered, and otherwise reads as a blocking one does. The flag is
the process's own, shared by the descriptor's duplicates: the stream's other
holders, such as the shell that started the program, never see it, unlike POSIX's
flag on a terminal's open file description. Writes to a standard stream still wait.

### Handle descriptors

A descriptor can hold a kernel handle (`FileOperations.wrapHandle`), the DesktopOS
form of an object descriptor such as Linux's dma-buf or memfd. It cannot be read,
written or seeked, unless it is a [memory file](#memory-files), and `readHandle` gives back a
new handle to the object with the rights it was wrapped with; `wrapHandle` must be given the
rights the handle has. The last close closes the handle. `fstat` reports a regular file whose
inode it shares only with its duplicates, empty unless the handle is a pageset, whose size it
reports, or a memory file's, whose length it reports.
A [local socket](local-sockets.md#what-can-be-passed) passes one as its handle, and
`posix_spawn` gives one to a child.

One holding an event end is watched on that end, so `poll` and epoll report the
[readiness](#readiness-and-poll) bits whoever holds the other end sets on it, and its
peer's closing as hang-up. That is what a GPU [sync file](../library/gpu/README.md#sync-files)
is. A memory file is always ready, as a regular file is. No other object a descriptor holds
has readiness, so `poll` reports `POLLERR` for it.

`mmap` of a descriptor holding a pageset maps the pageset from its start, with what
the handle allows: a `MAP_SHARED` mapping writes the pages only if the handle has
`kWrite`, and is refused otherwise, as a read-only file's is. So shared memory travels
between processes as a descriptor, as a memfd does on Linux, and a holder given a
read-only handle cannot write it. A [memory file](#memory-files) is one such descriptor made by
`memfd_create`. Any other handle is `ENODEV` to `mmap`. libgpu uses
handle descriptors to export GPU resources; see [libgpu](../library/gpu/README.md).
See `Files::pages` in [files.cpp](../library/base-cpp/files.cpp).

### Memory files

`memfd_create` makes a handle descriptor over a new anonymous pageset that reads, writes,
seeks and changes length as a regular file does, as a memfd does on Linux. It starts empty.
`ftruncate`, `posix_fallocate` and a write past the end grow it, and a write at an offset
past the end leaves zeroes between. Its pages are produced when first touched and charged to
the process that made it, wherever they are mapped, so a long file costs only what is
touched, and unlike a file in [/tmp](#temporary-files) nothing counts its length. `mmap`
and `readHandle` reach its pageset as for any handle descriptor. `MFD_CLOEXEC` changes
nothing, since no program image replaces another, and any flag but it and
`MFD_ALLOW_SEALING`, `MFD_HUGETLB` among them, is `EINVAL`. A name longer than 249 bytes is
`EINVAL`, as on Linux; the name is otherwise unused.

A pageset never shrinks, so the length is kept beside it. A write grows the pageset and
claims its pages (`pagesetAlloc`) to reach its bytes, copies them in with `pagesetWrite`,
and only then publishes the longer length, so a reader never finds zeroes where a write
went. A read copies out of a read-only mapping of the pageset, mapped again larger once the
file has grown past it. Shrinking zeroes the rest of the new last page and discards every
page past it with `pagesetDiscard`, as [TmpFs](#temporary-files) does, so they read as
zeroes if the file grows over them again. A mapping made while the file was longer still
reaches past the end: it reads zeroes there where Linux raises `SIGBUS`, and what it stores
there reappears if the file grows over it. `mmap` of more pages than the file has ever
reached fails with `ERANGE`, where Linux maps them and raises `SIGBUS` on access.

The length, the position and the seals belong to the open file description, which
duplicates share. Passed over a [local socket](local-sockets.md#what-can-be-passed) or to a
child by `posix_spawn`, the descriptor travels as its pageset and a page holding those
three, which the first pass moves them into, so every process holding it shares them, as
Linux's processes share one open file description. Each process reads and changes them
atomically in the page, with no message. Nothing orders a change of length in one process
against one in another, as Linux's inode lock does: a write growing the file while another
process shrinks it can leave the file long enough for the write, with zeroes where its bytes
went. See [memoryfiles.cpp](../library/base-cpp/memoryfiles.cpp).

`fcntl` adds seals with `F_ADD_SEALS` and reports them with `F_GET_SEALS` on a memory file
made with `MFD_ALLOW_SEALING`; one made without it starts with `F_SEAL_SEAL`, and any other
descriptor is `EINVAL`. `F_SEAL_SHRINK` and `F_SEAL_GROW` refuse a change of length with
`EPERM`. `F_SEAL_WRITE` and `F_SEAL_FUTURE_WRITE` act alike: they refuse `write` and `pwrite`
with `EPERM`, and `mmap` is then lent the pages without write rights, so a new shared mapping
cannot write them, though a private one can. Unlike Linux, `F_SEAL_WRITE` does not refuse
with `EBUSY` while a writable shared mapping exists, and that mapping can still store. Seals
are kept by the C library of each process holding the file, not the kernel: every holder's
handle to the pageset keeps the rights it was given, and every holder can write the page the
seals are in. So they keep cooperating programs from changing what they agreed not to, and do
not protect a receiver from a sender that means to change the bytes after sealing them; a
receiver that must not see them change copies them.

The suite's `memoryFiles` ([memoryfiles.cpp](../apps/testsuite/memoryfiles.cpp)) checks
reading, writing, seeking and changing the length, holes and cut-off bytes reading as
zeroes, a shared mapping, a 1 GB file mapped whole, each seal, and a file passed over a
local socket sharing its length, position and seals.

### Event counters

`eventfd()` makes a descriptor over a 64-bit count in this process, as Linux's does:
a `write` of 8 bytes adds to it and a `read` takes it whole, or one of it with
`EFD_SEMAPHORE`, and leaves zero (or the rest). A read of zero waits, and a write
that would take the count past `UINT64_MAX - 1` waits for a read; with `EFD_NONBLOCK`
or `O_NONBLOCK` both fail with `EAGAIN` instead. A buffer shorter than 8 bytes, or a
write of `UINT64_MAX`, is `EINVAL`. `EFD_CLOEXEC` changes nothing, since no program
image replaces another.

Its [readiness](#readiness-and-poll) is an event end the descriptor signals itself:
readable while the count is above zero and writable while it is below its maximum,
so `poll()` and epoll watch it as they watch a pipe. A counter cannot be passed to
another process or given to a child, since nothing outside the process holds the
count. See [counters.cpp](../library/base-cpp/counters.cpp).

The suite's `eventfd` ([apps/testsuite/eventfd.cpp](../apps/testsuite/eventfd.cpp))
checks counting, semaphores, the limits and their errors, nonblocking calls, readiness
through `poll()` and epoll, and a blocked read and an epoll wait each woken by another
thread's write.

## Pipes

A pipe is not a service's. `pipe()` creates a pageset holding a header and a 64 KB
ring, and an event pair whose two ends stand for the read and write sides; see
[pipe.h](../user-include/base/pipe.h) for the layout and
[pipes.cpp](../library/base-cpp/pipes.cpp) and [rings.cpp](../library/base-cpp/rings.cpp) for
the C library's side. A descriptor on an end maps the pages and holds that end's event. A child is
given an end as a handle to the pages and one to the event, through `Loader.launch`'s
`standardInRing` and `standardInRingEvent` and their siblings for output and error, and its C
library makes that descriptor 0, 1 or 2 on the pipe. A
[pseudoterminal](terminal.md#pseudoterminals) is built the same way, from two such rings. Every holder copies into or out of the same
ring, so bytes pass from a program to its child, or from one pipeline stage to the
next, with one copy on each side and no message. `spawn`, `posix_spawn` and the
[zsh port](../ports/zsh/README.md#pipelines)'s pipelines give pipe ends this way, and
nothing relays them. A descriptor that
[passes over a local socket](local-sockets.md#what-can-be-passed), such as a file, a device
or the socket itself, given as a standard stream reaches the child as itself; any other, such
as a network socket, is served to the child as a Stream
([the C library](../library/README.md#the-c-library)).

- Writers take a futex lock in the header to add bytes, and readers another to take
  them, so a reader and a writer never wait for each other's copy. Only the copy is
  done holding one. A writer then signals the read end, and a reader the write end; a
  blocked read or write waits on its own end's event for that signal, having cleared
  it and looked at the ring once more, as sockets do.
- The kernel reports the other side going: an end raises `kSignalPeerClosed` once
  every handle to the other end is closed, by whichever processes held them, however
  they ended. A read with nothing buffered and no writer left returns 0, and a write
  with no reader left raises `SIGPIPE` in the writer, as `raise()` would, and fails with `EPIPE`
  if that returns: its default action ends the program with status 141, without the log line or
  software exception other signals' default actions give, and a program ignoring or handling it
  sees `EPIPE`.
- A blocking write returns once all of it is in the ring, waiting for room as often
  as it needs. A write of up to 4096 bytes (`PIPE_BUF`) goes in whole, never split
  around another writer's bytes, including another process's; a larger one may be.
- `O_NONBLOCK` (through `pipe2` or `fcntl`) belongs to the process's description of
  the end, so a child given the end starts out blocking. A nonblocking read with
  nothing buffered and a writer left fails with `EAGAIN`; a nonblocking write takes
  what fits, failing with `EAGAIN` when that is nothing or when a write of up to
  `PIPE_BUF` would be split.
- Each end's readiness is on its own event (see [Readiness and poll](#readiness-and-poll)):
  the read end is readable while bytes are buffered, and the write end writable
  while `PIPE_BUF` bytes fit. `FIONREAD` counts the bytes buffered.
- Setting a bit from the ring is two steps, a change or a look and then a system
  call, so a writer's readable could land after a reader had taken those bytes and
  cleared it, and a reader's writable after a writer had filled the room. The header
  counts, for each bit, everyone between beginning such a set and finishing it, and a
  holder clearing a bit it found false waits for them and clears again if one began
  meanwhile (`PipeSetting` in [pipe.h](../user-include/base/pipe.h)). So once a read
  or write returns, its end's bits match the ring: an end `poll()` reports readable
  has bytes or the end of file for the next read, and one it reports writable takes a
  `PIPE_BUF` write whole, unless another holder of the end got there first.
- `fstat` reports a FIFO, `isatty` says no, and seeking, `pread` and `pwrite` are
  `ESPIPE`.
- Every holder can write every byte of the pages, so none takes the ring's place or size
  from them: both are [pipe.h](../user-include/base/pipe.h)'s constants, and a holder copies
  no more than the ring holds however many bytes the indices claim
  ([ring.h](../user-include/base/ring.h)). A holder that writes nonsense into the pages can
  garble the pipe's bytes and readiness, or leave a lock held (below), but cannot make another
  holder copy outside the pages.

Limitations:

- A process ended while it holds one of the header's locks, in the middle of a copy,
  leaves it held, and every other holder of that end then waits for it forever. One
  ended between changing the ring and finishing the set that follows leaves that bit's
  count raised, so every later read that empties the ring waits until no writer is
  left, and every write that fills it until no reader is.
- The last `close` of a descriptor on an end closes that end only once no read or
  write is still in progress on it: a thread blocked reading keeps the read end open,
  so a writer fails with `EPIPE` only after that read returns, as on Linux. A
  `poll()` on a write end likewise keeps it open, and so its reader from seeing end
  of file, until the `poll()` returns.
- A pipe end cannot be passed over a local socket (see
  [local sockets](local-sockets.md#what-can-be-passed)).
- Each pipe is 68 KB of pages, made as they are first touched and charged to the
  process that created it, which goes on paying after it exits while others hold the
  pipe (see [memory.md](../kernel/memory/memory.md)).

The suite's `usePipesAcrossProcesses` ([pipes.cpp](../apps/testsuite/pipes.cpp)) checks
records from two child processes arriving whole, end of file and `EPIPE` once a child
has exited, `poll` and `FIONREAD` on what a child wrote, nonblocking reads, and that
a nonblocking read after `poll` finds bytes while another thread writes in small
pieces, and a nonblocking write after `poll` finds room while one reads them.

Its pipe benchmark (`benchmarkPipes`, same file) pushes 4 MB through a pipe between
two threads, through `toybox cat` with a pipe on each side, and through
`zsh -fc "toybox cat | toybox cat"`:

```sh
tools/run.py test aarch64 --headless
grep "Pipe benchmark" out/aarch64/test/run.log
```

Measured 2026-10-15 on aarch64 test builds under QEMU TCG with 4 processors on an
Apple M1 Pro, one run per row, in KB/s. The first row is a build that served a
child's pipe to it as a Stream, as a descriptor that cannot be given to a child is,
32 KB per round trip, with a pipeline's bytes going through the shell:

| Build | Within a process | Through a child | Through a two-stage pipeline |
|---|---|---|---|
| Served as Streams | 32,152 | 4,908 | 3,657 |
| Shared ring | 149,238 | 108,345 | 36,935 |

## Byte-range locks

`fcntl` record locks (`F_SETLK`, `F_SETLKW`, `F_GETLK`, and `lockf` over them) are
advisory locks the file systems keep: reading and writing ignore them. Each file
system that serves regular files (the volumes [library/filesystem](../library/filesystem/volume.cpp)
serves, TmpFs and ArchiveFs) keeps one file's locks in a `LockState` and serves
[FileLocks](filesystem.capnp) channels on it, so all three lock alike; see
[lockservice.h](../user-include/filesystem/lockservice.h) and the table in
[locks.h](../user-include/filesystem/locks.h), which a host test checks
(`library/filesystem/locks_test.cpp`).

A lock belongs to the `FileLocks` channel it was set through, and `File.openLocks`
makes a new one. The C library keeps one per file in each process, found by the
file's device and inode, so every descriptor a process has on a file shares its
locks, and the owner is the process, as POSIX has it:

- A process's own locks are never in its way. Setting a range replaces what it held
  there, so a shared lock becomes exclusive in place, and unlocking part of a lock
  splits it.
- A shared lock waits for, or is refused by, another process's exclusive lock on an
  overlapping range; an exclusive one by any other process's lock. `F_SETLK` fails
  with `EAGAIN`, and `F_SETLKW` waits for the service's reply, holding up only the
  calling thread.
- `F_GETLK` reports the first conflicting lock, with the process ID its holder gave
  `File.openLocks`. The file system takes that number as given.
- Locks are released when the process exits, since its channels close, and when it
  closes its last descriptor on the file, which closes the channel. POSIX releases
  them at the first close of any descriptor on the file; here another descriptor
  still open keeps them.
- A shared lock needs a descriptor open for reading and an exclusive one a
  descriptor open for writing (`EBADF` otherwise). Ranges may reach past the end of
  the file, and a length of zero means to the end however far the file grows.

Limitations:

- No deadlock is detected: two processes each waiting with `F_SETLKW` for the
  other's lock wait until one of them is ended.
- A waiting `F_SETLKW` never fails with `EINTR`: it returns only once the lock is
  granted or the file system has gone.
- The open-file-description record locks (`F_OFD_SETLK`) are not provided: the
  `F_OFD_` commands fail with `EINVAL`. `flock` is; see
  [whole-file locks](#whole-file-locks).
- One owner may hold at most `RangeLocks::kOwnerLimit` ranges on one file; past
  that, `F_SETLK` fails with `ENOLCK`.

The suite's `sharesFiles` ([sharedfiles.cpp](../apps/testsuite/sharedfiles.cpp)) checks
these on the data volume, in `/tmp` and on the boot disk's FAT volume, with a child
process holding the other side, and SQLite's [port](../ports/sqlite/README.md)
depends on them.

### Whole-file locks

`flock` locks the whole file through a `FileLocks` channel of its own, which the
open file description opens the first time it is asked and closes with it. So the
lock belongs to the description, as BSD and Linux have it: `dup` shares it, closing
the last descriptor on the description releases it, and two descriptions in one
process conflict as two processes would.

- `LOCK_SH` and `LOCK_EX` need no particular access, so a descriptor open only for
  reading can hold an exclusive lock. Changing one kind to the other replaces it in
  one step, with no moment unlocked.
- `LOCK_NB` fails with `EWOULDBLOCK` when another owner's lock is in the way;
  without it the call waits for the service's reply, as `F_SETLKW` does, and never
  fails with `EINTR`.
- The channel is another owner beside the process's `fcntl` channel, so a `flock`
  and a record lock on the same file conflict, even within one process, as on BSD
  and unlike Linux, which keeps the two kinds apart.
- Only regular files are locked; anything else is `EINVAL`.
- A description passed to another process shares only its position with the
  sender's ([libc descriptors](#libc-descriptors-and-concurrency)), so a lock the
  receiver takes, such as a child on the standard output it was given, is its own: it
  conflicts with the sender's and ends with the receiver, where on Linux the two hold
  one lock.

`locksDescriptions` in the same suite checks these.

## Readiness and poll

A descriptor that can be not ready reports its readiness on one end of an
[event pair](../common-include/base/system/event.h), with the bits in
[readiness.h](../user-include/base/readiness.h): readable, writable and hang-up.
Whatever owns the state sets the bits, and the watched end's holder never changes
them, except a pipe's, a pseudoterminal's or a socket's, whose state both sides own.
`FileOperations.readinessSource` returns a new handle to a descriptor's watched end, or
no handle for a descriptor that is always ready (regular files, memory descriptors, memory files
and devices). The two sources that
are not event ends are an epoll descriptor's port (see [watch sets](#watch-sets)) and a
local socket's channel, whose own signals say whether a read or a write would wait (see
[local sockets](local-sockets.md#connections)). `readinessOf` and `readinessSignals` in
readiness.h translate the signals of all three, so `poll` and epoll treat them alike.

- A pipe end is watched on its own end of the pipe's event pair. Readers and writers
  in every process holding the pipe set the bits from the ring after changing it, and
  clear one they find stale; see [Pipes](#pipes).
- A pseudoterminal end is watched the same way on its end of the pseudoterminal's pair, its
  readable bit from the ring it reads and its writable bit from the ring it writes; see
  [pseudoterminals](terminal.md#pseudoterminals).
- A stream asks its service once with `Stream.readinessEvent` and keeps the end.
  The service sets the bits before it answers a call that changed them, so a caller
  polling after a read returns sees the state after that read. A service with
  several watchers of one state uses `ReadinessPublisher` from
  [publisher.h](../user-include/base/publisher.h). A stream whose service gave no
  event, or had already gone, is always ready.
- A socket's end is shared with the network service, and either side sets the bits
  from the state in the socket's pages, the client after clearing one it found stale;
  see [Sockets](network.md#sockets).
- An event end a [handle descriptor](#handle-descriptors) holds is watched on itself,
  and whoever holds its other end sets the bits, as libgpu does for a
  [sync file](../library/gpu/README.md#sync-files).
- `kSignalPeerClosed` on a watched end means its owner is gone, which `poll` reports
  as readable, writable and `POLLHUP`, since the read and the write both complete
  at once.

`poll` (and `select`, which converts to it) takes the sources with the table lock
held, then waits without it. It reads each source's signals and answers at once if
any entry is ready or the timeout is zero. Otherwise it creates a port, binds each
source with the bits its entry asked for plus the two hang-up bits, and waits once on
the port. A packet means a source changed, so the signals are read again and the wait
resumes until the same deadline if nothing is ready. Closing the sources cancels their
bindings; their last packets are taken before the port is closed, since a port
closed with packets queued is never freed. Nothing checks readiness on a timer, and
the only blocking call is `portWait`. See `Sysdeps<Poll>` in
[sysdeps.cpp](../library/base/mlibc/sysdeps.cpp).

Each call costs a handle duplicate and close per descriptor, and a port, its
bindings and a drain when it has to wait. A watch set keeps them between waits.

## Watch sets

`epoll_create1` makes a watch set: a descriptor holding a port and, for each
registered descriptor, its own handle to that descriptor's readiness source, bound to
the port from registration until removal. Registering costs a handle duplicate and a
binding once. `epoll_wait` is one `portWait` however many descriptors are registered,
and it looks only at the registrations whose packets it took. See
[watchset.cpp](../library/base-cpp/watchset.cpp), and
[bindings](../kernel/object/signals.md#bindings) for what the options below do.

A registration's flags choose its binding:

- **Level-triggered** (the default): a level binding. The kernel queues it again as
  its packet is taken while the source stays ready, so a descriptor not drained is
  reported by every wait, and when more are ready than a wait has room for, the ones
  it reported go behind the rest.
- **`EPOLLET`**: a one-shot level binding first, so a descriptor already ready when
  registered is reported; its packet replaces it with an edge binding, which reports
  when a watched bit rises. The bits are levels, so readable stays set while more data
  arrives: a reader has to read until `EAGAIN` before the next report, as epoll(7)
  tells edge-triggered readers to. Linux also reports more data arriving at a
  descriptor not yet drained; this does not.
- **`EPOLLONESHOT`**: a one-shot level binding, gone once it reports, until
  `EPOLL_CTL_MOD` binds the registration again.

A packet says the source was ready when it was queued, which may no longer be true:
the program may have read since. A wait reads the source's signals again before
reporting it, as Linux checks readiness when it reports, and a packet that turns out
stale reports nothing and the wait goes on to the same deadline. Once it has found an
event, a wait takes what else is queued without blocking, and stops when it is full
or comes back to a registration it already reported.

Every binding gets a key of its own. Modifying or removing a registration cancels its
binding, and a packet that was already queued (`kAlready` from `objectWaitCancel`)
then finds no registration under its key and is dropped. The set's lock is never held
while waiting, so other threads can add, modify and remove registrations during a
wait, and one added while ready wakes it.

Registrations are keyed by the descriptor number and the open file description
together, as Linux keys them, and last until the description's last descriptor
closes, not the registered number: a duplicate keeps a registration alive. Each
description records the sets it was registered with and tells them on that last close,
under the table lock that `EPOLL_CTL_ADD` also registers under, so a registration
racing the close is either seen by it or refused with `EBADF`.

An epoll descriptor's readiness source is its port, handed out observe-only, and
`kSignalReady` (packets queued) reads as readable, so `poll()` and other sets can
watch a set. The packets may be stale, so a set can read as readable until a wait on
it finds nothing. It is never writable.

Refusals follow Linux: `EPERM` for a descriptor that is always ready or has no
readiness, such as a regular file or a directory; `EINVAL` for a set watching itself,
a set operation on a descriptor that is not one, and a wait with no room; `EEXIST`
and `ENOENT` for adding a registration twice and changing one that is not there.
Reading or writing a set fails with `EINVAL`.

Limitations:

- No `EPOLLERR`, since no source has an error bit: a failed socket is readable,
  writable and hung up, as `poll` reports it.
- `EPOLLRDHUP` is reported only with `EPOLLHUP`. A socket whose peer shut down
  writing is readable, the read finding the end of the stream, but is not hung up
  until it can no longer send either.
- Nothing detects a cycle of sets watching each other, which Linux refuses with
  `ELOOP`; each set in one stays readable.
- `EPOLLEXCLUSIVE` and `EPOLLWAKEUP` are accepted and ignored. `epoll_pwait`'s
  signal mask is held for the wait, as `pselect`'s is, and a caught signal's
  handler ends it with `EINTR` ([attention](../kernel/attention.md#the-c-library)).

The suite's `epoll` ([apps/testsuite/epoll.cpp](../apps/testsuite/epoll.cpp)) checks
the three kinds of registration over pipes, waits woken from other threads, a wait
with less room than there are ready registrations, registrations ending with their
description, sets inside sets and `poll()`, and the refusals; `useSockets` serves a
connection the way an edge-triggered event loop does.

## Removal and limitations

What removing a disk does to its mounts is in
[storage.md](storage.md#block-cache-and-removable-media).

Hard links and atime are unsupported. Removing a directory something has open is not
deferred as a file's removal is: its cached copy goes stale, and a watch on it fails
with `kNotFound`.

The C library writes, sizes and allocates files up to 16 TB, as ext4 does with 4 KB blocks,
and refuses a longer one with `EFBIG`. A description maps its whole file, which the bound keeps
well within a process's addresses.

Block I/O copies through driver DMA memory: the driver copies between it and a
buffer it lent the volume's reader, a fill then moves that buffer's pages into the
file, and writeback collects a file's pages into one (see
[Block buffers](../drivers/README.md#block-buffers)). Direct DMA into file-cache
pages would require pinning, lifetime rules and scatter-gather support, and is not
part of the current file protocol.
