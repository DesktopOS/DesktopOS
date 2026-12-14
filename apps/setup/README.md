# Setup

`Setup` installs the system on a disk, and shows the machine's disks and changes them: it makes,
formats, labels, renames, lengthens and deletes partitions. It is opened from the launcher, and runs
as a [single instance](../../services/open.md#single-instances).

What it does to disks is the [setup library](../../library/setup/README.md)'s, which `sysinstall`,
`partition`, `mkdesktopfs` and `mkfat` share, so the rules are the same: nothing is moved or made
shorter, and the partitions holding the running system and `/User` are left alone.

## Installing

The Install page [installs](../../kernel/boot.md#installing-to-a-disk) the running system, or a build
from a web address or a folder
([over the network](../../kernel/boot.md#installing-over-the-network)), on the disk chosen. The disks
offered are those that can be written and are not RAM disks. At first it chooses one that is ready
for an install, or else one the running system is not on, or else one inside the machine, and the
largest of several. Below the choices it says where the build would go and what is kept to fall back
to, or everything in the way of installing it, each with what to do about it. An install ends by
putting the build first in this PC's [boot entries](../../services/storage.md#boot-entries) unless
that is turned off, as `sysinstall --no-boot-entry` does, and can also make the disk start on
[any PC it is plugged into](../../kernel/boot.md#installing-to-a-disk), as `sysinstall --removable`
does. Neither depends on the other. Once it has finished, the machine can be restarted.

The choices `sysinstall` has options for that the page does not are the command line, which is the
one `sysinstall` would choose, the partitions written, overwriting a slot that holds another kind of
volume, and installing a build again that is installed already.

**Prepare Disk…** [makes](../../services/storage.md#preparing-a-disk) the partitions an install needs
that the disk does not have, and can erase the disk first, which one without a GUID partition table
needs. It can make a user volume in the rest, encrypted or not, and asks for the
[user name](../../services/storage.md#the-user-name) to label it with.

**Keep This Build** is there when the running build's boots are
[still being counted](../../kernel/boot.md#falling-back) and an install would have to write over it.
It ends the count, as `sysinstall --confirm` does.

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

Where a volume is or is to be a user volume, **New Partition…**, **Format…** and **Label…** ask for
its label as a [user name](../../services/storage.md#the-user-name), which the label makes, and
refuse one that is not. An encrypted volume's recovery key is shown once it has been made, and is
kept nowhere.

## Working on disks

The library's operations block their thread, so [worker.h](worker.h) runs them, one at a time, on a
thread and executor of their own, and posts what they say to the window's. It surveys the disks for
the window after each, and when the partition layer says a partition has come or gone. An operation
is given the survey that was on the screen when it was asked for, so one about a disk that has
changed since is refused. While one runs nothing else can be started, and the window does not close.

What is in the way of an install is worked out with each survey, for the running build: a fetched
build's sizes are known only once its manifest has been read, so one too large for a slot is found
out when it is installed.

[installpage.cpp](installpage.cpp) and [disks.cpp](disks.cpp) are the pages, and reach the window
through `Frame` ([page.h](page.h)).
