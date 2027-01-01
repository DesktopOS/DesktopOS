/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Wireless firmware archive test
 *   Desktop Drivers
 **********************************************************/
// The archive reader on the build machine: an archive made here as tar makes one and, given the
// path of a real one, that it has what the driver asks for.
#include "archive.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

void add(std::vector<uint8_t> &archive, const char *name, char type, const std::string &contents,
         const char *link = "") {
  char header[512] = {};
  std::snprintf(header, 100, "%s", name);
  std::snprintf(header + 124, 12, "%011zo", contents.size());
  header[156] = type;
  std::snprintf(header + 157, 100, "%s", link);
  std::memcpy(header + 257, "ustar", 6);
  std::memset(header + 148, ' ', 8);
  unsigned sum = 0;
  for (auto byte : header) {
    sum += static_cast<uint8_t>(byte);
  }
  std::snprintf(header + 148, 8, "%06o", sum);
  archive.insert(archive.end(), header, header + sizeof(header));
  archive.insert(archive.end(), contents.begin(), contents.end());
  archive.resize((archive.size() + 511) / 512 * 512);
}

std::string textOf(const desktop::bwfm::Archive &archive, const char *name) {
  auto found = archive.find(name);
  return {found.begin(), found.end()};
}
} // namespace

int main(int count, char *arguments[]) {
  std::vector<uint8_t> bytes;
  add(bytes, "./brcm/", '5', "");
  add(bytes, "./brcm/one.bin", '0', std::string(700, 'a'));
  add(bytes, "./brcm/two.bin", '1', "", "./brcm/one.bin");
  add(bytes, "./brcm/three.bin", '2', "", "one.bin");
  add(bytes, "brcm/one.txt", '0', "text");
  add(bytes, "brcm/lost.bin", '1', "", "brcm/nothing.bin");
  auto whole = bytes;
  whole.resize(whole.size() + 1024);

  desktop::bwfm::Archive archive;
  check("an archive", archive.read(whole));
  check("a file", textOf(archive, "brcm/one.bin") == std::string(700, 'a'));
  check("a file after one that does not fill its blocks",
        textOf(archive, "brcm/one.txt") == "text");
  check("a hard link", textOf(archive, "brcm/two.bin") == std::string(700, 'a'));
  check("a symbolic link", textOf(archive, "brcm/three.bin") == std::string(700, 'a'));
  check("a link to nothing", archive.find("brcm/lost.bin").empty());
  check("a directory", archive.find("brcm/").empty());
  check("a file that is not there", archive.find("brcm/four.bin").empty());

  check("one that does not end", !archive.read(bytes));
  check("one that ends within a file", !archive.read(std::span(whole).first(1024 + 300)));
  auto damaged = whole;
  damaged[512] ^= 1;
  check("one with a damaged header", !archive.read(damaged));
  check("none at all", !archive.read({}));

  if (count > 1) {
    std::ifstream file(arguments[1], std::ios::binary);
    std::vector<uint8_t> real((std::istreambuf_iterator<char>(file)), {});
    check("the real one", archive.read(real));
    for (int i = 2; i < count; ++i) {
      std::printf("%s: %zu bytes\n", arguments[i], archive.find(arguments[i]).size());
    }
  }
  return failures ? 1 : 0;
}
