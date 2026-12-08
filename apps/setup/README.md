# Setup

`Setup` shows the machine's disks and changes them, in a window: it makes, formats, labels, renames,
lengthens and deletes partitions. It is opened from the launcher, and runs as a
[single instance](../../services/open.md#single-instances).

What it does to disks is the [setup library](../../library/setup/README.md)'s, which `partition`,
`mkdesktopfs` and `mkfat` share, so the rules are the same: nothing is moved or made shorter, and the
partitions holding the running system and `/User` are left alone.

## Disks

The table is an outline of the disks, each with its partitions and free space beneath it in the order
they are on the disk: its size, the format of the volume in it or what else it is recognized to hold,
what it is used for, where it is mounted, and its name in the
[partition layer](../../services/storage.md), which the library's messages and the command-line tools
use. The buttons below act on the row selected, and its context menu and the window's commands have
those and a few more.

| Command | What it does |
|---|---|
| **New Partition…** | Makes a partition in the free space selected, or on a disk selected, in the largest there is or the first with room for the size given. One for files is formatted as desktopfs, or as FAT32 for other systems to read too; an EFI system partition is formatted as FAT32; a system partition is a [slot](../../kernel/boot.md#installing-to-a-disk) that is left empty for an install |
| **Format…** | Replaces what a partition holds with an empty volume, which can be encrypted or marked as a user volume if it is desktopfs |
| **Label…** | [Changes the label](../../services/storage.md#changing-a-label) of the volume in a partition |
| **Rename Partition…** | Changes its name in the partition table |
| **Grow…** | Makes it longer, into the free space after it. A desktopfs volume fills it the next time it is mounted |
| **User Volume** | [Marks](../../services/storage.md#marking-a-user-volume) a volume as one `/User` may be, or takes the mark away |
| **Delete Partition…** | Deletes it and what it holds |
| **Erase Disk…** | Deletes every partition on a disk, and gives it an empty GUID partition table |

An encrypted volume's recovery key is shown once it has been made, and is kept nowhere.

## Working on disks

The library's operations block their thread, so [worker.h](worker.h) runs them, one at a time, on a
thread and executor of their own, and posts what they say to the window's. It surveys the disks for
the window after each, and when the partition layer says a partition has come or gone. An operation
is given the survey that was on the screen when it was asked for, so one about a disk that has
changed since is refused. While one runs nothing else can be started, and the window does not close.

[disks.cpp](disks.cpp) is the Disks page, and reaches the window through `Frame`
([page.h](page.h)).
