/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   C library system dependencies
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <mlibc/sysdep-signatures.hpp>

// mlibc includes this file to learn what this port implements. Every tag listed below is defined in
// sysdeps.cpp or thread.cpp; an unlisted tag resolves to NoImpl, and mlibc either returns ENOSYS
// from the call that needs it or fails to compile if the call is mandatory.
//
// The mandatory tags are static_asserted in mlibc's all-sysdeps.hpp. Isatty is optional but
// implemented because the C library queries it for every stream it opens, and the fallback logs a
// warning. Writev is present so vectored output takes the same descriptor path as Write; mlibc's
// fallback logs on every call, flooding the serial log. SetItimer is present for the same reason:
// the shell's line editor arms and disarms an alarm around every line it reads.
//
// The last five implement thread creation, which is also optional.
namespace mlibc {

struct DesktopSysdepTags : LibcPanic,
                           LibcLog,
                           Isatty,
                           Write,
                           Writev,
                           Read,
                           Readv,
                           Open,
                           Openat,
                           OpenDir,
                           ReadEntries,
                           Close,
                           Seek,
                           Stat,
                           Statvfs,
                           Fstatvfs,
                           Readlink,
                           Readlinkat,
                           TcbSet,
                           AnonAllocate,
                           AnonFree,
                           VmMap,
                           VmUnmap,
                           VmProtect,
                           ClockGet,
                           Sleep,
                           Yield,
                           Umask,
                           Exit,
                           FutexWake,
                           FutexWait,
                           PrepareStack,
                           Clone,
                           ThreadExit,
                           FutexTid,
                           GetTid,
                           GetPid,
                           GetPpid,
                           GetUid,
                           GetEuid,
                           GetGid,
                           GetEgid,
                           GetEntropy,
                           GetHostname,
                           GetLoginR,
                           GetPgid,
                           GetPriority,
                           GetRusage,
                           SetPgid,
                           Access,
                           GetCwd,
                           Chdir,
                           Ftruncate,
                           Truncate,
                           Unlinkat,
                           Rmdir,
                           Mkdir,
                           Mkdirat,
                           Rename,
                           Renameat,
                           Fsync,
                           Faccessat,
                           Chmod,
                           Fchmod,
                           Fchmodat,
                           Fchownat,
                           Utimensat,
                           Dup,
                           Dup2,
                           Fcntl,
                           Pipe,
                           Waitpid,
                           Poll,
                           Pselect,
                           Tcgetattr,
                           Tcsetattr,
                           Ttyname,
                           Tcgetwinsize,
                           Ioctl,
                           Sigaction,
                           Sigprocmask,
                           Kill,
                           SetItimer,
                           Times,
                           Sysconf,
                           Uname {};

template <typename Tag> using Sysdeps = SysdepOf<DesktopSysdepTags, Tag>;

struct SysdepTraits {
  // Netlink is Linux's interface to its network stack. There is no network stack here; the flag
  // tells mlibc's resolver not to use it.
  static constexpr bool usesRtNetlink = false;
};
} // namespace mlibc
