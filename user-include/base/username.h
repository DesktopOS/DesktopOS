/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The user name
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <stddef.h>
#include <string_view>

// The person using the system is named by the label of the user volume: the label in lower case,
// where that is a user name. The Time service publishes it, the C library gives it to getpwuid()
// and getlogin(), and PosixFs writes it into /etc/passwd and /etc/group. See
// services/storage.md#the-user-name.
//
// Header only and free of allocation, so the C library can follow it.
namespace desktop::base {

// The longest user name, in bytes: what Linux's utmp records hold.
inline constexpr size_t kUserNameSize = 32;

// The user name while there is no user volume, or its label makes none.
inline constexpr char kDefaultUserName[] = "user";

// printf formats of the one user's line in /etc/passwd, given its name twice, as its login name and
// its full name, and of its group's line in /etc/group, given the name once: user and group ID
// 1000, home directory /Home and the shell zsh. See services/files.md#permissions.
inline constexpr char kPasswdLine[] = "%s:*:1000:1000:%s:/Home:/Desktop/Tools/zsh\n";
inline constexpr char kGroupLine[] = "%s:*:1000:\n";

// Whether `name` is a user name, ignoring case: at most kUserNameSize ASCII letters, digits, `.`,
// `_` and `-`, POSIX's portable set, not starting with `-`, which programs would read as an option,
// not all digits, which chown and the like would read as an ID, and neither `.` nor `..`.
inline bool isUserName(std::string_view name) {
  if (name.empty() || (name.size() > kUserNameSize) || (name.front() == '-') || (name == ".") ||
      (name == "..")) {
    return false;
  }
  auto digits = true;
  for (auto character : name) {
    auto letter =
        ((character >= 'a') && (character <= 'z')) || ((character >= 'A') && (character <= 'Z'));
    auto digit = (character >= '0') && (character <= '9');
    if (!letter && !digit && (character != '.') && (character != '_') && (character != '-')) {
      return false;
    }
    digits = digits && digit;
  }
  return !digits;
}

// The user name a user volume's label makes, terminated: the label in lower case. False, leaving
// `into` empty, if that is not a user name.
inline bool userNameOf(std::string_view label, char (&into)[kUserNameSize + 1]) {
  into[0] = '\0';
  if (!isUserName(label)) {
    return false;
  }
  size_t length = 0;
  for (auto character : label) {
    into[length++] = ((character >= 'A') && (character <= 'Z'))
                         ? static_cast<char>(character - 'A' + 'a')
                         : character;
  }
  into[length] = '\0';
  return true;
}
} // namespace desktop::base
