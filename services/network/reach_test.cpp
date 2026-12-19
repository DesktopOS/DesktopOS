/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Network reach
 *   Desktop Network Service
 **********************************************************/
#include "reach.h"

#include <arpa/inet.h>
#include <cstdio>
#include <cstring>
#include <network/hosts.h>

// Where addresses lead, on the build machine: this machine, the local network or the internet, as
// the network service grants reach by. See services/network.md#reach.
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

void expect(const char *text, Destination destination, const Surroundings &surroundings = {}) {
  if (classify(parse(text), surroundings) != destination) {
    printf("check failed: %s led somewhere else\n", text);
    ++failures;
  }
}
} // namespace

int main() {
  for (auto text : {"127.0.0.1", "127.255.0.9", "0.0.0.0", "::1", "::", "::ffff:127.0.0.1"}) {
    expect(text, Destination::kHost);
  }
  for (auto text :
       {"10.0.2.2", "172.16.0.1", "172.31.255.255", "192.168.1.1", "169.254.3.4", "100.64.0.1",
        "224.0.0.251", "255.255.255.255", "fe80::1", "fec0::2", "fd00::1", "fc12::1", "ff02::fb",
        "::ffff:192.168.1.1", "64:ff9b::10.0.0.1", "64:ff9b::127.0.0.1"}) {
    expect(text, Destination::kLocal);
  }
  for (auto text : {"8.8.8.8", "172.32.0.1", "100.128.0.1", "192.0.2.1", "2001:db8::1",
                    "2606:4700::1111", "::ffff:8.8.8.8", "64:ff9b::8.8.8.8"}) {
    expect(text, Destination::kInternet);
  }

  // A machine's own addresses lead to it, and its interfaces' prefixes are local, IPv6 global ones
  // included, since a printer often has one.
  Surroundings here;
  here.own = {parse("203.0.113.7"), parse("2001:db8:1::7")};
  here.onLink = {{parse("203.0.113.0"), 24}, {parse("2001:db8:1::"), 64}};
  expect("203.0.113.7", Destination::kHost, here);
  expect("2001:db8:1::7", Destination::kHost, here);
  expect("203.0.113.200", Destination::kLocal, here);
  expect("2001:db8:1::1234", Destination::kLocal, here);
  expect("203.0.114.1", Destination::kInternet, here);
  expect("2001:db8:2::1", Destination::kInternet, here);

  // What a tunnel's specific route carries is local, but for this machine, and for an IPv4 address
  // written as an IPv6 one, which no tunnel carries.
  auto tunneled = here;
  tunneled.tunneled = true;
  for (auto text : {"198.51.100.9", "2001:db8:5::9", "64:ff9b::198.51.100.9", "203.0.113.200"}) {
    expect(text, Destination::kLocal, tunneled);
  }
  expect("203.0.113.7", Destination::kHost, tunneled);
  expect("::ffff:198.51.100.9", Destination::kInternet, tunneled);

  // Only a loopback address may be bound without network:local.
  check(isLoopback(parse("127.0.0.1")) && isLoopback(parse("127.1.2.3")) &&
            isLoopback(parse("::1")),
        "loopback addresses are loopback");
  check(!isLoopback(parse("0.0.0.0")) && !isLoopback(parse("::")) &&
            !isLoopback(parse("10.0.2.15")) && !isLoopback(parse("::2")),
        "other addresses are not loopback");

  Reach none;
  Reach internet{"", "", true, false};
  Reach local{"", "", false, true};
  auto near = parse("10.0.2.2"), far = parse("192.0.2.1");
  check(reaches(none, Destination::kHost, parse("127.0.0.1")) &&
            !reaches(none, Destination::kLocal, near) &&
            !reaches(none, Destination::kInternet, far),
        "network alone reaches only this machine");
  check(reaches(internet, Destination::kInternet, far) &&
            !reaches(internet, Destination::kLocal, near),
        "the internet is not the local network");
  check(reaches(local, Destination::kLocal, near) && !reaches(local, Destination::kInternet, far),
        "the local network is not the internet");

  // The hosts a use may name, each written one way.
  for (auto host :
       {"example.com", "a-b.example.com", "*.example.com", "192.0.2.1", "_x.example.com"}) {
    if (!isHost(host)) {
      printf("check failed: %s is a host\n", host);
      ++failures;
    }
  }
  for (auto host :
       {"", "com", "*", "*.", "*.com", "*example.com", "a.*.com", "Example.com", "example.com.",
        ".example.com", "a..com", "-a.com", "a-.com", "a b.com", "example.com/x"}) {
    if (isHost(host)) {
      printf("check failed: \"%s\" is not a host\n", host);
      ++failures;
    }
  }
  check(holdsName("*.example.com", "a.example.com") &&
            holdsName("*.example.com", "a.b.example.com") &&
            !holdsName("*.example.com", "example.com") &&
            !holdsName("*.example.com", "badexample.com") &&
            holdsName("example.com", "example.com") && !holdsName("example.com", "a.example.com"),
        "a host stands for itself, and one after *. for what is under it");

  // Given hosts, only they may be looked up, and only the addresses they had reached, as either
  // family writes them; and an address of theirs on the local network still needs network:local.
  Reach listed;
  listed.hosts = std::make_shared<Hosts>(
      std::vector<std::string>{"example.com", "*.example.org", "198.51.100.7", "Bad host"});
  check(listed.hosts->mayLookUp("example.com") && listed.hosts->mayLookUp("a.example.org") &&
            !listed.hosts->mayLookUp("example.org") && !listed.hosts->mayLookUp("example.net"),
        "only the hosts given may be looked up");
  check(!reaches(listed, Destination::kInternet, far), "an address not looked up is out of reach");
  listed.hosts->found(far);
  listed.hosts->found(near);
  check(reaches(listed, Destination::kInternet, far) &&
            reaches(listed, Destination::kInternet, parse("::ffff:192.0.2.1")) &&
            reaches(listed, Destination::kInternet, parse("198.51.100.7")) &&
            !reaches(listed, Destination::kInternet, parse("192.0.2.2")),
        "the addresses of the hosts given are reached and no others");
  check(!reaches(listed, Destination::kLocal, near), "a host on the local network is out of reach");
  for (size_t index = 0; index < Hosts::kMostAddresses; ++index) {
    auto address = parse("203.0.0.0");
    address.bytes[2] = static_cast<uint8_t>(index >> 8);
    address.bytes[3] = static_cast<uint8_t>(index);
    listed.hosts->found(address);
  }
  check(!listed.hosts->holds(far) && listed.hosts->holds(parse("198.51.100.7")),
        "the address found longest ago is forgotten first");

  if (failures) {
    printf("%d network reach check(s) failed.\n", failures);
  }
  return failures ? 1 : 0;
}
