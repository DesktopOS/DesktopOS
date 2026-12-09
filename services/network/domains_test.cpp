/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Domain names
 *   Desktop Network Service
 **********************************************************/
#include "domains.h"

#include <cstdio>
#include <optional>

// Which domain a name is in and what a short one stands for, on the build machine. See
// services/network.md#name-resolution.
namespace {
using namespace desktop::network;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

std::optional<std::string> normalized(std::string name) {
  return normalizeName(name) ? std::optional(name) : std::nullopt;
}

void names() {
  check(normalized("Host.Example") == "host.example", "a name is lowercased");
  check(normalized("host.example.") == "host.example", "a trailing dot is dropped");
  check(normalized("_service._tcp.example") == "_service._tcp.example", "underscores are allowed");
  for (auto bad : {"", ".", "..", "host..example", ".example", "host example", "host\texample"}) {
    check(!normalized(bad), bad);
  }
  check(normalized(std::string(63, 'a')).has_value(), "a label of 63 bytes is allowed");
  check(!normalized(std::string(64, 'a')), "a label of 64 bytes is not");
  std::string longest;
  while (longest.size() < 250) {
    longest += "a.";
  }
  check(normalized(longest + "aaa").has_value(), "a name of 253 bytes is allowed");
  check(!normalized(longest + "aaaa"), "a name of 254 bytes is not");
}

void domains() {
  const std::vector<std::string> all = {"tail.test", "deep.tail.test", "64.100.in-addr.arpa"};
  check(longestDomain("peer.tail.test", all) == 9, "a name under a domain is in it");
  check(longestDomain("tail.test", all) == 9, "a domain is in itself");
  check(longestDomain("a.b.deep.tail.test", all) == 14, "the longest domain counts");
  check(!longestDomain("nottail.test", all), "a domain starts at a label");
  check(!longestDomain("test", all), "a domain's parent is not in it");
  check(!longestDomain("tail.test.example", all), "a domain is a name's end");
  check(longestDomain("7.0.64.100.in-addr.arpa", all) == 19, "reverse names are names");
  check(!longestDomain("7.0.164.100.in-addr.arpa", all), "a reverse domain starts at a label");
  check(!longestDomain("peer.tail.test", {}), "nothing is in no domain");
}

void searched() {
  using Names = std::vector<std::string>;
  const Names search = {"tail.test", "example", "tail.test"};
  check(namesFor("peer", false, search) == Names{"peer.tail.test", "peer.example", "peer"},
        "a short name is looked up in each domain once, then as it is");
  check(namesFor("peer", true, search) == Names{"peer"}, "a whole name is looked up as it is");
  check(namesFor("peer.lan", false, search) == Names{"peer.lan"},
        "a name with a dot is looked up as it is");
  check(namesFor("peer", false, {}) == Names{"peer"}, "with no domains a name is itself");
  Names tooLong = {std::string(250, 'a')};
  check(namesFor("peer", false, tooLong) == Names{"peer"}, "a name too long to be one is left out");
}
} // namespace

int main() {
  names();
  domains();
  searched();
  return failures ? 1 : 0;
}
