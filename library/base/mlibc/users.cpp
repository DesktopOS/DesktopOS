/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The user and group databases
 *   Desktop Base Library
 **********************************************************/
#include <stdio.h>

// What mlibc's pwd.cpp and grp.cpp read in place of /etc/passwd and /etc/group
// (tools/mlibc-overlay.py substitutes these for their fopen calls), so getpwuid(), getpwnam(),
// getgrgid() and the rest keep mlibc's parsing.
//
// There is one user. Every process reports user and group ID zero (the GetUid sysdeps), and that
// user's home directory is /Home and its shell zsh. The name is "user": nothing on the system names
// its owner, and a program that needs another, such as ssh's default remote user, takes it from
// its own arguments.
namespace mlibc {
namespace {
constexpr char kPasswd[] = "user:*:0:0:User:/Home:/Desktop/Apps/zsh\n";
constexpr char kGroup[] = "user:*:0:\n";

// Read-only, so the buffer is never written despite fmemopen's signature.
FILE *open(const char *contents, size_t size) {
  return fmemopen(const_cast<char *>(contents), size - 1, "r");
}
} // namespace

FILE *desktop_open_passwd() { return open(kPasswd, sizeof(kPasswd)); }

FILE *desktop_open_group() { return open(kGroup, sizeof(kGroup)); }
} // namespace mlibc
