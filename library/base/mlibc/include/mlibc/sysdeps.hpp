/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
// fallback logs on every call, flooding the serial log. SetItimer and GetItimer run ITIMER_REAL
// on a thread of the library's (library/base/alarm.cpp).
//
// The five from PrepareStack implement thread creation, which is also optional. GetCurrentStackInfo
// gives pthread_getattr_np the first thread's stack; mlibc's fallback reads /proc/self/maps.
// ThreadSetname and ThreadGetname keep pthread names in the kernel. The
// socket tags at the end go to the descriptor table's socket entries, which serve network sockets
// and local (AF_UNIX) ones; mlibc builds send(), sendto(), recv() and recvfrom() on MsgSend and
// MsgRecv. InetConfigured answers getaddrinfo()'s AI_ADDRCONFIG from the network service, and the
// four interface-name tags answer from its configuration too (ifaddrs.cpp). The three Epoll tags go
// to the descriptor table's watch sets. Madvise and MemfdCreate are called by madvise() and
// memfd_create(), which sysdeps.cpp defines itself, since mlibc's are in its Linux option.
namespace mlibc {

struct DesktopSysdepTags : LibcPanic,
                           LibcLog,
                           Isatty,
                           Write,
                           Writev,
                           Read,
                           Readv,
                           Pread,
                           Pwrite,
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
                           Symlink,
                           Symlinkat,
                           Link,
                           Linkat,
                           TcbSet,
                           AnonAllocate,
                           AnonFree,
                           VmMap,
                           VmUnmap,
                           VmProtect,
                           Madvise,
                           MemfdCreate,
                           PosixMadvise,
                           Msync,
                           ClockGet,
                           ClockGetres,
                           ClockSet,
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
                           GetCurrentStackInfo,
                           ThreadSetname,
                           ThreadGetname,
                           GetTid,
                           GetPid,
                           GetPpid,
                           GetUid,
                           GetEuid,
                           GetGid,
                           GetEgid,
                           GetResuid,
                           GetResgid,
                           SetUid,
                           SetEuid,
                           SetReuid,
                           SetResuid,
                           SetGid,
                           SetEgid,
                           SetRegid,
                           SetResgid,
                           GetGroups,
                           GetEntropy,
                           GetHostname,
                           GetLoginR,
                           GetPgid,
                           GetPriority,
                           SetPriority,
                           Nice,
                           GetRusage,
                           GetRlimit,
                           SetRlimit,
                           SetPgid,
                           Access,
                           GetCwd,
                           Chdir,
                           Fchdir,
                           Ftruncate,
                           Fallocate,
                           Truncate,
                           Unlinkat,
                           Rmdir,
                           Mkdir,
                           Mkdirat,
                           Rename,
                           Renameat,
                           Fsync,
                           Fdatasync,
                           Sync,
                           Faccessat,
                           Chmod,
                           Fchmod,
                           Fchmodat,
                           Fchownat,
                           Utimensat,
                           Dup,
                           Dup2,
                           Fcntl,
                           Flock,
                           Pipe,
                           Waitpid,
                           Poll,
                           Ppoll,
                           Pselect,
                           EpollCreate,
                           EpollCtl,
                           EpollPwait,
                           EventfdCreate,
                           Tcgetattr,
                           Tcsetattr,
                           Tcdrain,
                           Ttyname,
                           Tcgetwinsize,
                           Openpt,
                           Ptsname,
                           Unlockpt,
                           Ioctl,
                           Sigaction,
                           Sigaltstack,
                           Sigprocmask,
                           Sigsuspend,
                           Pause,
                           Sigpending,
                           Sigtimedwait,
                           Kill,
                           SetItimer,
                           GetItimer,
                           Times,
                           Sysconf,
                           Uname,
                           Socket,
                           Socketpair,
                           Bind,
                           Connect,
                           Listen,
                           Accept,
                           MsgSend,
                           MsgRecv,
                           GetSockopt,
                           SetSockopt,
                           Shutdown,
                           Sockname,
                           Peername,
                           InetConfigured,
                           IfNametoindex,
                           IfIndextoname,
                           IfNameindex,
                           IfFreeNameindex {};

template <typename Tag> using Sysdeps = SysdepOf<DesktopSysdepTags, Tag>;

struct SysdepTraits {
  // Netlink is Linux's interface to its network stack. Ours is the network service; the flag tells
  // mlibc's interface-name functions, such as if_nameindex(), not to use netlink.
  static constexpr bool usesRtNetlink = false;
};
} // namespace mlibc
