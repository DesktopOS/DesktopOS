//===----------------------------------------------------------------------===//
//
//   An empty stand-in for libc++'s <__locale_dir/locale_base_api/ibm.h>, ahead
//   of libc++'s own include directory on user mode's path.
//
//   libcxx/include/__locale_dir/locale_base_api.h picks a platform's locale
//   backend by macro, and this target -- bare ELF over mlibc -- matches none of
//   them, so it lands in the trailing #else. That branch is written against a C
//   library that has newlocale, strtof_l, strcoll_l and the rest, which mlibc
//   does; the one thing it does first is include this header, which defines
//   strtod_l, strtof_l, strtold_l and vasprintf for a library that has none of
//   them. Every one of those is a redefinition here, and each is an error
//   rather than a duplicate because libc++ marks its own with an abi_tag that
//   mlibc's earlier declaration does not carry.
//
//   Upstream's extension point for this is a __locale_dir/support/<platform>.h
//   plus a branch naming it, which is a change to the submodule. Until there is
//   one, the branch is right and only its first include is wrong.
//
//===----------------------------------------------------------------------===//

#ifndef _LIBCPP___LOCALE_DIR_LOCALE_BASE_API_IBM_H
#define _LIBCPP___LOCALE_DIR_LOCALE_BASE_API_IBM_H

#endif // _LIBCPP___LOCALE_DIR_LOCALE_BASE_API_IBM_H
