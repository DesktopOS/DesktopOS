/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   C library system dependencies
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <mlibc/sysdep-signatures.hpp>

// This is the file mlibc includes to find out what this port implements. Every tag listed below has
// a definition in sysdeps.cpp or thread.cpp; a tag that is not listed resolves to NoImpl, and mlibc
// either returns ENOSYS from the call that wanted it or fails to compile if the call was mandatory.
//
// The sixteen mandatory tags are static_asserted in mlibc's all-sysdeps.hpp. Isatty is not
// mandatory but is answered here because the C library asks it of every stream it opens, and the
// default without it is a warning on the way to a value that is right anyway. Writev is present so
// vectored output takes the same descriptor path as Write; mlibc's fallback logs on every call,
// which turns a line-oriented producer into a serial-log flood. SetItimer is there for the same
// reason: the shell's line editor arms and disarms an alarm around every line it reads.
//
// The last five are thread creation, and none of them is mandatory either -- which is why a program
// that never made a thread built and ran for as long as it did without them.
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
  // Netlink is a Linux interface for talking to its network stack. There is no network stack here,
  // and the flag exists so that mlibc's resolver knows which way to ask rather than as a claim
  // about the kernel.
  static constexpr bool usesRtNetlink = false;
};
} // namespace mlibc
