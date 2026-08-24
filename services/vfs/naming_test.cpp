/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

  check("a label nothing else has", mountPointName("DESKTOPOS", {}), "DESKTOPOS");
  check("the second of a name", mountPointName("DATA", names({"DATA"})), "DATA (2)");
  check("the third of a name", mountPointName("DATA", names({"DATA", "DATA (2)"})), "DATA (3)");

  // The gap is filled rather than skipped past: what matters is that the name is free, not that it
  // is the highest.
  check("a gap in the numbering", mountPointName("DATA", names({"DATA", "DATA (3)"})), "DATA (2)");

  // Collisions are found the way every other name here is matched, so a volume cannot slip past a
  // taken name by having been labelled in another case.
  check("a collision in another case", mountPointName("data", names({"DATA"})), "data (2)");

  // A label that already ends in a number is not special. It is a name like any other, and the one
  // that collides with it gets the next.
  check("a label that looks numbered", mountPointName("DATA (2)", {}), "DATA (2)");
  check("colliding with a numbered label", mountPointName("DATA (2)", names({"DATA (2)"})),
        "DATA (2) (2)");

  check("no label at all", mountPointName("", {}), "Untitled");
  check("a label of spaces", mountPointName("   ", {}), "Untitled");
  check("two volumes with no label", mountPointName("", names({"Untitled"})), "Untitled (2)");

  // A label is a fixed-width field and holds whatever was written there.
  check("a padded label", mountPointName("  DATA ", {}), "DATA");

  // One component, always. A label carrying a separator would otherwise name two directories.
  check("a label with a separator", mountPointName("A/B", {}), "A_B");

  if (failures) {
    printf("%d mount point name(s) were wrong.\n", failures);
    return 1;
  }

  printf("Mount point naming behaved.\n");
  return 0;
}
