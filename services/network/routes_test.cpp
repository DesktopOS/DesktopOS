/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tunnel routes
 *   Desktop Network Service
 **********************************************************/
#include "routes.h"

#include <arpa/inet.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// Which tunnel carries a destination, on the build machine. See services/network.md#routing.
namespace {
using namespace desktop::network;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

Address parse(const char *text) {
  Address address;
  address.ipv6 = strchr(text, ':') != nullptr;
  if (inet_pton(address.ipv6 ? AF_INET6 : AF_INET, text, address.bytes.data()) != 1) {
    printf("check failed: %s is not an address\n", text);
    ++failures;
  }
  return address;
}

// "address/length".
Prefix prefix(const char *text) {
  std::string whole = text;
  auto slash = whole.find('/');
  return {parse(whole.substr(0, slash).c_str()),
          static_cast<unsigned>(atoi(whole.c_str() + slash + 1))};
}

std::vector<Prefix> prefixes(std::initializer_list<const char *> texts) {
  std::vector<Prefix> all;
  for (auto text : texts) {
    all.push_back(prefix(text));
  }
  return all;
}

// The table only compares tunnels, so any two distinct addresses do.
int marks[2];
auto *const kFirst = reinterpret_cast<Tunnel *>(&marks[0]);
auto *const kSecond = reinterpret_cast<Tunnel *>(&marks[1]);

void expect(const RouteTable &table, const char *destination, const Tunnel *tunnel,
            unsigned length = 0) {
  const auto *found = table.find(parse(destination));
  if ((found ? found->tunnel : nullptr) != tunnel || (found && found->prefix.length != length)) {
    printf("check failed: %s found %s\n", destination, found ? "another route" : "no route");
    ++failures;
  }
}

void longest() {
  RouteTable table;
  check(table.empty() && !table.find(parse("10.0.0.1")), "an empty table holds nothing");

  table.replace(kFirst, prefixes({"100.64.0.0/10", "100.100.1.1/32", "10.0.0.0/8", "fd00::/8",
                                  "fd00:1::/32", "2001:db8::1/128"}));
  table.replace(kSecond, prefixes({"10.1.0.0/16", "100.100.0.0/16", "0.0.0.0/0", "::/0"}));
  expect(table, "100.100.1.1", kFirst, 32);
  expect(table, "100.100.1.2", kSecond, 16);
  expect(table, "100.101.0.1", kFirst, 10);
  expect(table, "10.1.2.3", kSecond, 16);
  expect(table, "10.2.2.3", kFirst, 8);
  expect(table, "8.8.8.8", kSecond, 0);
  expect(table, "fd00:1::9", kFirst, 32);
  expect(table, "fd00:2::9", kFirst, 8);
  expect(table, "2001:db8::1", kFirst, 128);
  expect(table, "2001:db8::2", kSecond, 0);

  // Among one tunnel's routes alone.
  const auto *own = table.find(parse("10.1.2.3"), kFirst);
  check(own && own->tunnel == kFirst && own->prefix.length == 8,
        "a tunnel carries from its own address what another's longer route takes");
  own = table.find(parse("100.100.1.1"), kFirst);
  check(own && own->prefix.length == 32, "a tunnel's own longest prefix decides");
  check(!table.find(parse("8.8.8.8"), kFirst) && !table.find(parse("fe80::1"), kSecond),
        "a tunnel carries only what its routes hold");

  table.replace(kSecond, {});
  expect(table, "8.8.8.8", nullptr);
  expect(table, "10.1.2.3", kFirst, 8);
  expect(table, "2001:db8::2", nullptr);
  table.replace(kFirst, {});
  check(table.empty(), "removing every route empties the table");
}

// Addresses that mean something only here stay out of a tunnel that carries everything.
void excluded() {
  RouteTable table;
  table.replace(kFirst, prefixes({"0.0.0.0/0", "::/0"}));
  for (auto text : {"0.0.0.0", "0.1.2.3", "127.0.0.1", "169.254.1.1", "224.0.0.251",
                    "239.255.255.250", "255.255.255.255", "::", "::1", "::ffff:8.8.8.8", "fe80::1",
                    "febf::1", "ff02::1", "ff0e::1"}) {
    expect(table, text, nullptr);
  }
  for (auto text : {"1.1.1.1", "169.253.0.1", "223.255.255.255", "64:ff9b::8.8.8.8", "fd00::1",
                    "fec0::1", "2001:db8::1"}) {
    expect(table, text, kFirst, 0);
  }
}

void replacing() {
  // Host bits are dropped, and the same prefix given twice is one route.
  RouteTable table;
  table.replace(kFirst, prefixes({"192.168.7.9/24", "192.168.7.0/24", "2001:db8::ffff/64"}));
  check(table.all().size() == 2, "a repeated prefix is one route");
  check(table.all()[0].prefix == prefix("192.168.7.0/24") &&
            table.all()[1].prefix == prefix("2001:db8::/64"),
        "routes keep only their prefix's bits");

  // Of two tunnels with one prefix, the first to have it keeps it, when it names its routes again
  // too, and the other takes over once it goes.
  table.replace(kSecond, prefixes({"192.168.7.0/24"}));
  expect(table, "192.168.7.1", kFirst, 24);
  table.replace(kFirst, prefixes({"192.168.7.0/24", "10.0.0.0/8"}));
  expect(table, "192.168.7.1", kFirst, 24);
  table.replace(kFirst, prefixes({"10.0.0.0/8"}));
  expect(table, "192.168.7.1", kSecond, 24);
  table.replace(kFirst, prefixes({"10.0.0.0/8", "192.168.7.0/24"}));
  expect(table, "192.168.7.1", kSecond, 24);
}

void specific() {
  auto is = [](const char *text) { return RouteTable::Route{prefix(text), kFirst}.specific(); };
  check(is("10.0.0.0/8") && is("100.64.0.0/10") && is("203.0.113.9/32") && is("2001::/16") &&
            is("2001:db8::1/128"),
        "routes for particular networks are specific");
  check(!is("0.0.0.0/0") && !is("128.0.0.0/1") && !is("8.0.0.0/7") && !is("::/0") &&
            !is("2000::/3"),
        "routes for much of the internet are not specific");
}

// The search against the plain definition, over many routes of every length.
void many() {
  uint32_t state = 1;
  auto next = [&] { return state = state * 1664525 + 1013904223; };
  auto random = [&](bool ipv6) {
    // Few distinct leading bits, so prefixes nest and collide.
    Address address;
    address.ipv6 = ipv6;
    address.bytes[0] = ipv6 ? 0x20 : 10;
    for (unsigned index = 1; index < address.bits() / 8; ++index) {
      address.bytes[index] = (next() >> 16) & 0x81;
    }
    return address;
  };

  RouteTable table;
  std::vector<Prefix> given[2];
  for (int index = 0; index < 400; ++index) {
    auto ipv6 = (index & 1) != 0;
    auto length = (next() >> 16) % (ipv6 ? 129 : 33);
    given[(index >> 1) & 1].push_back({random(ipv6), length});
  }
  table.replace(kFirst, given[0]);
  table.replace(kSecond, given[1]);
  for (int index = 0; index < 4000; ++index) {
    auto destination = random((index & 1) != 0);
    const RouteTable::Route *wanted = nullptr;
    for (const auto &route : table.all()) {
      if (route.prefix.contains(destination) &&
          (!wanted || route.prefix.length > wanted->prefix.length)) {
        wanted = &route;
      }
    }
    if (table.find(destination) != wanted) {
      check(false, "the search agrees with the longest matching prefix");
      return;
    }
  }
}
} // namespace

int main() {
  longest();
  excluded();
  replacing();
  specific();
  many();
  if (failures) {
    printf("%d tunnel route check(s) failed.\n", failures);
  }
  return failures ? 1 : 0;
}
