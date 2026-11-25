/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Saving a file in place safely
 *   Desktop Base Library
 **********************************************************/
#pragma once

// This system's own calls: for a program that was given a file to save but not its folder, so it
// cannot write a copy beside it and rename that over it, a draft it writes what the file is to hold
// into and exchanges with the file, so a stop at any point leaves the file as it was or as it was
// saved, never half written (services/files.md#safe-saves); and for one copying a file, a clone.

#ifdef __cplusplus
extern "C" {
#endif

// A new, empty file on the same volume as the one `descriptor` has open for writing, which no
// folder names, returned open for reading and writing. It goes once nothing has it, as Linux's
// O_TMPFILE files do. -1 with errno EBADF for a descriptor not open for writing, EINVAL for one
// that is not a regular file, EROFS for a read-only volume, EOPNOTSUPP where the file system has no
// drafts, and ENOSPC for a full volume.
int fdraft(int descriptor);

// Swaps what the files two descriptors open for writing hold, their bytes, length and modification
// time, in one step: each keeps its name, inode, mode and creation time. What was written through
// either is written back first, and each descriptor reads the other's contents after, from its own
// position. Durable once one of them is synced. -1 with errno EXDEV for files on two volumes,
// EINVAL for the same file or one that is not a regular file, EBADF for a descriptor not open for
// writing, EROFS for a read-only volume, and EOPNOTSUPP where the file system cannot.
int fexchange(int descriptor, int other);

// Makes the file `descriptor` has open for writing hold what the file `from` has open holds, its
// bytes and length, sharing the blocks they are stored in rather than copying them: a clone, which
// takes little space and no time in proportion to the file, and of which a later write to either
// file takes blocks of its own. What the file held goes. Neither descriptor's position moves. -1
// with errno EXDEV for files on two volumes and EOPNOTSUPP where the file system cannot, either of
// which a program copies the file for instead; EINVAL for the same file, one that is not a regular
// file or one the file system does not clone; EBADF for `descriptor` not open for writing; and
// EROFS for a read-only volume. See services/files.md#clones.
int fclone(int descriptor, int from);

#ifdef __cplusplus
}
#endif
