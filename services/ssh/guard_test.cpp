/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Whose connections are answered
 *   SSH Server Tests
 **********************************************************/
#include "../keys/wire.h"
#include "awake.h"
#include "guard.h"
#include "settling.h"
#include <arpa/inet.h>
#include <cstdio>
#include <string>

using desktop::keys::Writer;
using desktop::ssh::Address;
using desktop::ssh::Failures;
using desktop::ssh::InterfaceAddress;
using desktop::ssh::readLogin;
using desktop::ssh::Refusal;
using desktop::ssh::refusal;

namespace {
int failures = 0;

void check(bool good, const char *what) {
  if (!good) {
    fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

Address address(const char *text) {
  Address made;
  made.six = std::string(text).contains(':');
  check(inet_pton(made.six ? AF_INET6 : AF_INET, text, made.bytes.data()) == 1, text);
  return made;
}

void testAddresses() {
  check(address("127.3.2.1").loopback() && address("::1").loopback() &&
            !address("10.0.0.1").loopback() && !address("fe80::1").loopback(),
        "loopback is told apart");
  check(address("fd7a::12").text() == "fd7a::12" && address("10.0.0.7").text() == "10.0.0.7",
        "an address is written as people write it");
  check(address("10.1.2.3").shares(address("10.1.9.9"), 16) &&
            !address("10.1.2.3").shares(address("10.1.9.9"), 24) &&
            !address("10.1.2.3").shares(address("::a01:203"), 0),
        "networks are compared by their prefix, within a family");
}

void testRefusals() {
  const std::vector<InterfaceAddress> own{{"loopback", address("127.0.0.1"), 8},
                                          {"ethernet/0", address("192.168.1.5"), 24},
                                          {"ethernet/0", address("fd00:1::5"), 64},
                                          {"tunnel/0", address("100.64.0.5"), 32}};
  auto lan = address("192.168.1.5");
  auto vpn = address("100.64.0.5");

  check(refusal(address("192.168.1.9"), lan, own, false) == Refusal::None &&
            refusal(address("100.64.0.9"), vpn, own, false) == Refusal::None,
        "the local network and VPNs may connect");
  check(refusal(address("127.0.0.1"), address("127.0.0.1"), own, false) == Refusal::Itself &&
            refusal(lan, lan, own, false) == Refusal::Itself &&
            refusal(address("fd00:1::5"), address("fd00:1::5"), own, false) == Refusal::Itself &&
            refusal(vpn, lan, own, false) == Refusal::Itself,
        "this computer may not, by any of its addresses");
  check(refusal(address("192.168.1.9"), lan, own, true) == Refusal::NotTunnel,
        "the local network may not where only VPNs may");
  check(refusal(address("100.64.0.9"), vpn, own, true) == Refusal::None, "a VPN then may");
  check(refusal(address("192.168.1.9"), vpn, own, true) == Refusal::NotTunnel,
        "the local network may not by the VPN's address");
}

void testFailures() {
  using namespace std::chrono_literals;
  Failures failing;
  Failures::Clock::time_point now{};
  auto one = address("192.168.1.9");
  for (unsigned count = 0; count < Failures::kForgiven; ++count) {
    failing.failed(one, now);
  }
  check(failing.wait(one, now) == 0s, "the first failures cost nothing");
  failing.failed(one, now);
  check(failing.wait(one, now) == 1s, "then each connection waits");
  failing.failed(one, now);
  check(failing.wait(one, now) == 2s, "for longer each time");
  for (auto count = 0; count < 40; ++count) {
    failing.failed(one, now);
  }
  check(failing.wait(one, now) == Failures::kLongest, "up to a limit");
  check(failing.wait(address("192.168.1.10"), now) == 0s, "another address waits for nothing");
  check(failing.wait(one, now + Failures::kRemembered) == 0s, "failures are forgotten in time");
  failing.succeeded(one);
  check(failing.wait(one, now) == 0s, "and by logging in");

  for (unsigned count = 0; count <= Failures::kForgiven; ++count) {
    failing.failed(address(("fd00:1::" + std::to_string(count + 1)).c_str()), now);
  }
  check((failing.wait(address("fd00:1::99"), now) == 1s) &&
            (failing.wait(address("fd00:2::99"), now) == 0s),
        "one computer's IPv6 addresses count as one");

  // The oldest is dropped for a new one.
  Failures many;
  for (unsigned count = 0; count <= Failures::kForgiven; ++count) {
    many.failed(one, now);
  }
  for (size_t count = 0; count < Failures::kMostAddresses; ++count) {
    auto other = "10.0." + std::to_string(count / 256) + "." + std::to_string(count % 256);
    many.failed(address(other.c_str()), now + 1s);
  }
  check(many.wait(one, now + 1s) == 0s, "only so many addresses are remembered");
}

void testLogin() {
  const std::vector<uint8_t> session(32, 7);
  const std::vector<uint8_t> other(32, 8);
  const std::vector<uint8_t> key{1, 2, 3};
  const std::vector<uint8_t> host{4, 5, 6};
  struct Request {
    std::vector<uint8_t> session;
    uint8_t message = 50;
    std::string service = "ssh-connection";
    std::string method = "publickey";
    uint8_t hasSignature = 1;
    std::string algorithm = "ssh-ed25519";
    std::vector<uint8_t> key;
    std::vector<uint8_t> host;
    bool more = false;
  };
  auto read = [&](const Request &request) {
    Writer writer;
    writer.string(request.session);
    writer.byte(request.message);
    writer.text("someone");
    writer.text(request.service);
    writer.text(request.method);
    writer.byte(request.hasSignature);
    writer.text(request.algorithm);
    writer.string(request.key);
    if (!request.host.empty()) {
      writer.string(request.host);
    }
    if (request.more) {
      writer.byte(0);
    }
    return readLogin(writer.bytes, session, key, "ssh-ed25519", host);
  };
  const Request plain{.session = session, .key = key};
  auto bound = plain;
  bound.method = "publickey-hostbound-v00@openssh.com";
  bound.host = host;
  check((read(plain) == "someone") && (read(bound) == "someone"),
        "a request to log in here is read, naming this computer or not");

  auto changed = [&](Request request, auto change) {
    change(request);
    return !read(request);
  };
  check(changed(plain, [&](Request &request) { request.session = other; }),
        "another connection's request is not");
  check(changed(plain, [](Request &request) { request.message = 51; }), "nor another message");
  check(changed(plain, [](Request &request) { request.service = "ssh-userauth"; }),
        "nor another service's");
  check(changed(plain, [](Request &request) { request.method = "hostbased"; }),
        "nor another way to log in");
  check(changed(plain, [](Request &request) { request.hasSignature = 0; }),
        "nor one without a signature");
  check(changed(plain, [](Request &request) { request.algorithm = "ssh-rsa"; }),
        "nor another algorithm's");
  check(changed(plain, [&](Request &request) { request.key = host; }), "nor another key's");
  check(changed(bound, [&](Request &request) { request.host = key; }), "nor another computer's");
  check(changed(bound, [](Request &request) { request.host.clear(); }),
        "nor one that should name a computer and does not");
  check(changed(plain, [](Request &request) { request.more = true; }), "nor one with more in it");
  check(!readLogin({}, session, key, "ssh-ed25519", host), "nor nothing");

  Writer writer;
  writer.string({});
  writer.byte(50);
  writer.text("someone");
  writer.text("ssh-connection");
  writer.text("publickey");
  writer.byte(1);
  writer.text("ssh-ed25519");
  writer.string(key);
  check(!readLogin(writer.bytes, {}, key, "ssh-ed25519", host),
        "nor any on a connection with no name yet");

  Writer weak;
  weak.string(session);
  weak.byte(50);
  weak.text("someone");
  weak.text("ssh-connection");
  weak.text("publickey");
  weak.byte(1);
  weak.text("ssh-rsa");
  weak.string(key);
  check(!readLogin(weak.bytes, session, key, "ssh-rsa", host), "nor one signed with SHA-1");
}

void testLogged() {
  check(desktop::ssh::logged("a\nb\x1b[31mc") == "a?b?[31mc", "a line of the log is one line");
  check(desktop::ssh::logged(std::string(1000, 'a')).size() == 256, "and not too long");
}

void testAwake() {
  using desktop::ssh::Awake;
  using desktop::ssh::awakeFor;
  const auto now = std::chrono::steady_clock::now();
  check(awakeFor(true, true, {}, now) == Awake::Reachable, "plugged in, it stays awake");
  check(awakeFor(true, false, {}, now) == Awake::No, "unless the person would not have it");
  check(awakeFor(false, true, {}, now) == Awake::No, "nor on the battery");
  check(awakeFor(false, false, now - std::chrono::minutes(14), now) == Awake::InUse,
        "but for a session used lately it does");
  check(awakeFor(false, false, now - std::chrono::minutes(15), now) == Awake::No,
        "and not for one left alone");
}

// What a terminal types when it is sent `text`: the place it was last told to go to, each time it
// is asked.
std::string answers(const std::string &text) {
  std::string typed;
  std::string place = "1;1";
  for (size_t at = 0; (at = text.find("\33[", at)) != std::string::npos;) {
    at += 2;
    auto end = text.find_first_not_of("0123456789;", at);
    if (end == std::string::npos) {
      break;
    }
    auto numbers = text.substr(at, end - at);
    if (text[end] == 'H') {
      place = numbers;
    } else if ((text[end] == 'n') && (numbers == "6")) {
      typed += "\33[" + place + "R";
    }
  }
  return typed;
}

void testSettling() {
  uint32_t last = 7;
  auto random = [&] { return last = last * 1103515245 + 12345; };
  desktop::ssh::Settling settling(24, 80, random);
  check(settling.possible() && !desktop::ssh::Settling(2, 3, random).possible(),
        "a terminal large enough is asked");

  auto asked = settling.ask();
  auto expected = answers(asked);
  check(!settling.hear(answers("\33[5;5H\33[6n") + "typed") &&
            !settling.hear(answers(asked + "x").substr(1)),
        "neither what was typed nor most of an answer settles it");
  check(!settling.hear(expected.substr(0, 9)) && settling.hear(expected.substr(9)),
        "an answer in parts does, after whatever came before");

  // The answers to one ask do not stand for another's, but a late one still counts.
  desktop::ssh::Settling again(24, 80, random);
  auto first = again.ask();
  auto second = again.ask();
  check((first != second) && !again.hear(expected) && again.hear(answers(first)),
        "a late answer counts, and one to another ask does not");

  // Whatever it cannot have been asked is not enough, however much there is.
  desktop::ssh::Settling flooded(24, 80, random);
  (void)flooded.ask();
  std::string flood;
  for (unsigned row = 1; row <= 24; ++row) {
    for (unsigned column = 1; column <= 80; ++column) {
      flood += "\33[" + std::to_string(row) + ";" + std::to_string(column) + "R";
    }
  }
  check(!flooded.hear(flood), "an answer for every place does not settle it");
}
} // namespace

int main() {
  testSettling();
  testAddresses();
  testRefusals();
  testFailures();
  testLogin();
  testLogged();
  testAwake();
  return failures ? 1 : 0;
}
