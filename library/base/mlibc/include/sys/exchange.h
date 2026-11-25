/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Saving a file in place safely
 *   Desktop Base Library
 **********************************************************/
#pragma once

// This system's own calls, for a program that was given a file to save but not its folder, so it
// cannot write a copy beside it and rename that over it. It writes what the file is to hold into a
// draft and exchanges the two: a stop at any point leaves the file as it was or as it was saved,
// never half written. See services/files.md#safe-saves.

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

#ifdef __cplusplus
}
#endif
