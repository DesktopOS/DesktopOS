/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   User name tests
 *   Desktop Base Library
 **********************************************************/
#include <base/username.h>
#include <stdio.h>
#include <string>

// The user name a user volume's label makes, and the lines the user database is made of, on the
// build machine. See services/storage.md#the-user-name.
namespace {

int failures = 0;

void check(const char *what, const std::string &got, const std::string &wanted) {
  if (got != wanted) {
    printf("%s: expected \"%s\", got \"%s\"\n", what, wanted.c_str(), got.c_str());
    ++failures;
  }
}

// The user name `label` makes, or empty if it makes none.
std::string nameOf(const std::string &label) {
  char name[desktop::base::kUserNameSize + 1] = "unwritten";
  auto made = desktop::base::userNameOf(label, name);
  if (made != (name[0] != '\0')) {
    printf("%s: userNameOf said %d but gave \"%s\"\n", label.c_str(), made, name);
    ++failures;
  }
  return name;
}

// The line `format` makes of `name`, as the C library and PosixFs make it.
std::string line(const char *format, const char *name) {
  char text[256];
  snprintf(text, sizeof(text), format, name, name);
  return text;
}
} // namespace

int main() {
  check("a lower-case label", nameOf("andrew"), "andrew");
  check("a capitalized label", nameOf("User"), "user");
  check("letters, digits and the three marks", nameOf("A.Harper_2-x"), "a.harper_2-x");
  check("a label as long as a name may be", nameOf(std::string(32, 'A')), std::string(32, 'a'));
  check("a digit first", nameOf("2fast"), "2fast");

  for (const auto *refused : {"", "Andrew Harper", "-andrew", "1000", ".", "..", "Andr\u00e9e",
                              "user:x", "a/b", "tab\there"}) {
    check(refused, nameOf(refused), "");
  }
  check("a label longer than a name may be", nameOf(std::string(33, 'a')), "");

  check("the passwd line", line(desktop::base::kPasswdLine, "andrew"),
        "andrew:*:1000:1000:andrew:/Home:/Desktop/Tools/zsh\n");
  check("the group line", line(desktop::base::kGroupLine, "andrew"), "andrew:*:1000:\n");

  if (failures) {
    printf("%d user name checks failed\n", failures);
  }
  return failures ? 1 : 0;
}
