/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   sysctl
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <base/process.h>
#include <base/stats.h>
#include <cstdio>
#include <cstring>

// One named value, or a subtree of them, as raw text.
//
// This is the scripting surface: `sysctl memory.free` prints a number and nothing else, so a script
// reads it without parsing anything. It controls nothing, whatever the name suggests -- the name is
// kept because it is the one people already reach for, and the alternative that reads naturally is
// taken by stat(1).
//
// The names live in text.cpp rather than in the schema, for the reason the schema gives for not
// being a mounted tree of files: a string-keyed surface is unversioned, and putting one in the
// interface would make it the interface. Here it is one program's index into a typed answer.
namespace {

void usage() {
  printf("usage: sysctl [-n] [name]\n");
  printf("  -n  print values without their names\n");
  printf("With no name, prints everything. A name that is a prefix prints its subtree.\n");
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  const char *name = nullptr;
  auto bare = false;

  for (int argument = 1; argument < argc; ++argument) {
    if (!strcmp(argv[argument], "-n")) {
      bare = true;
    } else if (!strcmp(argv[argument], "-h") || !strcmp(argv[argument], "--help")) {
      usage();
      return 0;
    } else if (argv[argument][0] == '-') {
      fprintf(stderr, "sysctl: %s is not an option.\n", argv[argument]);
      usage();
      return 1;
    } else if (name) {
      fprintf(stderr, "sysctl: one name at a time.\n");
      return 1;
    } else {
      name = argv[argument];
    }
  }

  using namespace desktop::stats::text;

  // Only what the name needs. Asking for memory.free should not cost a process list, and the
  // service holds nothing back to make a second question cheap.
  desktop::stats::Snapshot snapshot;
  if (!desktop::stats::read(snapshot, wantedFor(name ? name : ""))) {
    fprintf(stderr, "sysctl: could not read the machine.\n");
    return 1;
  }

  // An exact name first. A name that is both a value and a prefix would otherwise print its own
  // subtree instead of itself, and there is no reason a caller naming a value should get a list.
  std::string value;
  if (name && namedValue(snapshot, name, value)) {
    printf(bare ? "%s\n" : "%s", bare ? value.c_str() : name);
    if (!bare) {
      printf(" = %s\n", value.c_str());
    }
    return 0;
  }

  auto printed = 0;
  eachNamedValue(snapshot, name ? name : "",
                 [&](const std::string &found, const std::string &text) {
                   ++printed;
                   if (bare) {
                     printf("%s\n", text.c_str());
                   } else {
                     printf("%s = %s\n", found.c_str(), text.c_str());
                   }
                 });

  if (!printed) {
    fprintf(stderr, "sysctl: nothing answers to \"%s\".\n", name ? name : "");
    return 1;
  }

  return 0;
}
