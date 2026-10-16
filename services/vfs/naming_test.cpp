/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Mount point naming tests
 *   Desktop Core Program
 **********************************************************/
#include "naming.h"

#include <stdio.h>
#include <string>
#include <vector>

// What a volume's mount point is called is policy, and policy is testable on the build machine
// without booting anything. Exactly the arrangement services/loader/manifest_test.cpp uses.
namespace {

int failures = 0;

void check(const char *what, const std::string &got, const std::string &wanted) {
  if (got != wanted) {
    printf("%s: expected \"%s\", got \"%s\"\n", what, wanted.c_str(), got.c_str());
    ++failures;
  }
}

std::vector<std::string> names(std::initializer_list<const char *> from) {
  return std::vector<std::string>(from.begin(), from.end());
}
} // namespace

int main() {
  using desktop::vfs::mountPointName;

  // A volume named alone, or arriving when nothing has its label.
  auto alone = [](const char *label, std::vector<std::string> taken) {
    return mountPointName(label, "USB", false, taken);
  };

  check("a label nothing else has", alone("DESKTOPOS", {}), "DESKTOPOS");
  check("a label nothing else has, on a device of unknown kind",
        mountPointName("DESKTOPOS", "", false, {}), "DESKTOPOS");

  // Several volumes named together with one label each say what they are on, including the first.
  check("a shared label", mountPointName("Data", "SSD", true, {}), "Data (SSD)");
  check("a shared label, second of its kind",
        mountPointName("Data", "USB", true, names({"Data (SSD)", "Data (USB)"})), "Data (USB 2)");
  check("a shared label, third of its kind",
        mountPointName("Data", "USB", true, names({"Data (USB)", "Data (USB 2)"})), "Data (USB 3)");

  // A volume arriving beside one with its label is qualified, and the one already mounted keeps its
  // name, since paths through it may be in use.
  check("arriving beside a volume with its label",
        mountPointName("Data", "USB", true, names({"Data"})), "Data (USB)");
  check("arriving beside qualified volumes",
        mountPointName("Data", "USB", true, names({"Data (SSD)", "Data (RAM disk)"})),
        "Data (USB)");

  // Taken by a volume with another label that happens to be spelled this way.
  check("a plain name taken by another label", alone("Data", names({"Data"})), "Data (USB)");

  // The gap is filled rather than skipped past: what matters is that the name is free, not that it
  // is the highest.
  check("a gap in the numbering",
        mountPointName("Data", "USB", true, names({"Data (USB)", "Data (USB 3)"})), "Data (USB 2)");

  // Without a kind to say, numbers are all there is, and the first of a shared label keeps the
  // plain name.
  check("a shared label of unknown kind", mountPointName("DATA", "", true, {}), "DATA");
  check("the second of unknown kind", mountPointName("DATA", "", true, names({"DATA"})),
        "DATA (2)");
  check("the third of unknown kind", mountPointName("DATA", "", true, names({"DATA", "DATA (2)"})),
        "DATA (3)");

  // Collisions are found the way every other name here is matched, so a volume cannot slip past a
  // taken name by having been labelled in another case.
  check("a collision in another case", alone("data", names({"DATA"})), "data (USB)");
  check("a qualified collision in another case",
        mountPointName("data", "USB", true, names({"DATA (usb)"})), "data (USB 2)");

  // A label that already ends in a parenthesis is not special. It is a name like any other.
  check("a label that looks qualified", alone("DATA (2)", {}), "DATA (2)");
  check("colliding with a label that looks qualified", alone("DATA (2)", names({"DATA (2)"})),
        "DATA (2) (USB)");

  check("no label at all", alone("", {}), "Untitled");
  check("a label of spaces", alone("   ", {}), "Untitled");
  check("two volumes with no label", alone("", names({"Untitled"})), "Untitled (USB)");

  // A label is a fixed-width field and holds whatever was written there.
  check("a padded label", alone("  DATA ", {}), "DATA");

  // One component, always. A label carrying a separator would otherwise name two directories.
  check("a label with a separator", alone("A/B", {}), "A_B");

  if (failures) {
    printf("%d mount point name(s) were wrong.\n", failures);
    return 1;
  }

  printf("Mount point naming behaved.\n");
  return 0;
}
