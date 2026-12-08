# The setup library

What the disk utilities do to disks: `sysinstall`, `mkdesktopfs`, `mkfat`, `partition` and `fsck`
print what this library does, and hold little more than their options, and
[Setup](../../apps/setup/README.md) shows it in a window. It is a static library, linked as an
archive into each of them, so a program takes only the files it uses: one that does not fetch builds
needs no `libcurl`. It is not part of the [SDK](../sdk.md).

| Header | What it does |
|---|---|
| [report.h](report.h) | How an operation says what it is doing and why it could not |
| [disks.h](disks.h) | Surveys disks, partitions and mounts, and reads and writes a partition whole |
| [partition.h](partition.h) | Changes what partitions a disk [has](../../services/storage.md#partitioning-a-disk) |
| [prepare.h](prepare.h) | Gives a disk the partitions an install [needs](../../services/storage.md#preparing-a-disk) |
| [format.h](format.h) | Recognizes what a partition holds, [formats](../../services/storage.md#formatting-a-partition) one, and [labels](../../services/storage.md#changing-a-label) its volume |
| [build.h](build.h) | Where a build to install comes from |
| [bootfiles.h](bootfiles.h) | A build's files on an EFI system partition: installing them, the command line, the boot counter |
| [firmware.h](firmware.h) | What the firmware [starts](../../services/storage.md#boot-entries), and adding the installed build to it |
| [install.h](install.h) | Chooses where a build goes, says what is in the way, and [installs](../../kernel/boot.md#installing-to-a-disk) it |

## Reporting

Nothing here prints. An operation is given a `Report`, or a `Services` holding one, and returns
whether it succeeded. A problem has a text and a `Problem`, which is what a program decides by when
it can offer a way past it: `sysinstall` adds the option that does, such as `--esp` or `--force`. So
the library's texts name no program's options. They have no final period, so that a program can add
to them.

[`Console`](../../apps/disks/console.h) is the command-line programs' `Report`.

## Builds

A [`Build`](build.h) is identified, then loaded, then read: which build it is comes first, so that it
can be compared with the one installed before much is fetched. `RunningBuild` is the system the
machine is running, and `FetchedBuild` the one a
[manifest](../../kernel/boot.md#installing-over-the-network) names, at a URL or in a directory.
Installing is the same for both, and another place to get builds from is another kind of `Build`.

## Threads

An operation runs on one executor, which its `Services` was made with. Fetching and writing files
block the thread, so a program with a window runs operations on a thread of its own, as Setup's
[worker](../../apps/setup/worker.h) does.
