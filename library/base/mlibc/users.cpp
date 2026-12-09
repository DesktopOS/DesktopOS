/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The user and group databases
 *   Desktop Base Library
 **********************************************************/
#include "users.h"

#include <base/username.h>
#include <stdio.h>

// What mlibc's pwd.cpp and grp.cpp read in place of /etc/passwd and /etc/group
// (tools/mlibc-overlay.py substitutes these for their fopen calls), so getpwuid(), getpwnam(),
// getgrgid() and the rest keep mlibc's parsing without a walk to /etc for every lookup. PosixFs
// makes the files /etc serves from the same lines and name, so a program reading /etc/passwd itself
// finds the same user (services/files.md#settings-files).
//
// There is one user. Every process reports user and group ID 1000 (the GetUid sysdeps), and that
// user's home directory is /Home and its shell zsh. Its name, and its group's, is the one the user
// volume's label makes (services/storage.md#the-user-name), read again at each open, so a program
// that looks it up after the label changes finds the new name.
namespace mlibc {
namespace {
// The line `format` makes of the system's user name, in a buffer the stream owns and frees as it
// closes, since several may be open at once.
FILE *open(const char *format) {
  char name[sizeof(desktop::base::PublishedRegion::user)];
  systemUserName(name);
  char text[sizeof(desktop::base::kPasswdLine) + 2 * sizeof(name)];
  auto length = snprintf(text, sizeof(text), format, name, name);
  if ((length < 0) || (static_cast<size_t>(length) >= sizeof(text))) {
    return nullptr;
  }

  // One more byte than the text, for the terminator an update-mode stream keeps at its end.
  auto size = static_cast<size_t>(length);
  auto *stream = fmemopen(nullptr, size + 1, "w+");
  if (stream && ((fwrite(text, 1, size, stream) != size) || fseek(stream, 0, SEEK_SET))) {
    fclose(stream);
    return nullptr;
  }
  return stream;
}
} // namespace

FILE *desktop_open_passwd() { return open(desktop::base::kPasswdLine); }

// The group's line names it once, and the second name is not used.
FILE *desktop_open_group() { return open(desktop::base::kGroupLine); }
} // namespace mlibc
