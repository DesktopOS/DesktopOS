/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   <sys/types.h> -- kernel-owned, not generated from llvm-libc
 **********************************************************/
/*
 * llvm-libc's generated <sys/types.h> is fine except for one thing: alongside
 * the POSIX scalar types it includes the whole llvm-libc-types/pthread_*.h set,
 * and those are the headers that #error out on a non-Linux target --
 * __mutex_type.h and pthread_once_t.h both end in "not defined for the target
 * platform". Including <sys/types.h> anywhere therefore failed the build
 * outright, which is why this is written out rather than generated.
 *
 * It is llvm-libc's own list with the pthread entries removed. The pthread
 * types are not lost: ../pthread.h defines them, for the reasons set out there.
 * Nothing that includes <sys/types.h> here wants them -- the only consumer is
 * dlmalloc, for off_t and size_t.
 */
#pragma once
#include <__llvm-libc-common.h>
#include <llvm-libc-types/blkcnt_t.h>
#include <llvm-libc-types/blksize_t.h>
#include <llvm-libc-types/clockid_t.h>
#include <llvm-libc-types/dev_t.h>
#include <llvm-libc-types/gid_t.h>
#include <llvm-libc-types/ino_t.h>
#include <llvm-libc-types/mode_t.h>
#include <llvm-libc-types/nlink_t.h>
#include <llvm-libc-types/off_t.h>
#include <llvm-libc-types/pid_t.h>
#include <llvm-libc-types/size_t.h>
#include <llvm-libc-types/ssize_t.h>
#include <llvm-libc-types/suseconds_t.h>
#include <llvm-libc-types/time_t.h>
#include <llvm-libc-types/uid_t.h>
