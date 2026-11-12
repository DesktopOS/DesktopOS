/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   sysctl
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <base/process.h>
#include <base/stats.h>
#include <cstdio>
#include <cstring>

// Prints one named value, or a subtree of values, as raw text.
//
// The scripting interface: `sysctl memory.free` prints only a number, so scripts need no parsing.
// It changes nothing despite the name, which is kept because it is the one people reach for, and
// the more natural alternative is taken by stat(1).
//
// The names are defined in text.cpp rather than the schema, for the reason the schema gives for not
// being a mounted file tree: a string-keyed interface is unversioned, and adding one to the schema
// would make it the real interface. Here it is one program's index into typed data.
namespace {

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: sysctl [-n] [name]\n");
  fprintf(out, "  -n  print values without their names\n");
  fprintf(out, "With no name, prints everything. A name that is a prefix prints its subtree.\n");
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  const char *name = nullptr;
  auto bare = false;

  for (int argument = 1; argument < argc; ++argument) {
    if (!strcmp(argv[argument], "-n")) {
      bare = true;
    } else if (!strcmp(argv[argument], "-h") || !strcmp(argv[argument], "--help")) {
      return usage(0);
    } else if (argv[argument][0] == '-') {
      fprintf(stderr, "sysctl: %s is not an option.\n", argv[argument]);
      return usage(1);
    } else if (name) {
      fprintf(stderr, "sysctl: one name at a time.\n");
      return 1;
    } else {
      name = argv[argument];
    }
  }

  using namespace desktop::stats::text;

  // Only what the name needs, so reading memory.free does not fetch the process list; the service
  // caches nothing that would make a second query cheaper.
  desktop::stats::Snapshot snapshot;
  if (!desktop::stats::read(snapshot, wantedFor(name ? name : ""))) {
    fprintf(stderr, "sysctl: could not read machine statistics.\n");
    return 1;
  }

  // An exact name first. Otherwise a name that is both a value and a prefix would print its subtree
  // instead of itself.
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
    fprintf(stderr, "sysctl: unknown name \"%s\".\n", name ? name : "");
    return 1;
  }

  return 0;
}
