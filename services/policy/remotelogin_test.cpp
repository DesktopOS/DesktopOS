/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Who may log in from another computer: tests
 **********************************************************/
#include "remoteitem.h"
#include "remotelogin.h"

#include "../keys/wire.h"
#include "../ssh/publickey.h"

#include <cstdio>
#include <settings/json.h>
#include <string>

namespace desktop::policy {
namespace {

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    std::fprintf(stderr, "Remote login: %s.\n", what);
    ++failures;
  }
}

constexpr const char *kEverything = "Full access";

// A public key of `type` made of `parts`, as a .pub file writes it.
std::string line(std::string_view type, const std::vector<std::vector<uint8_t>> &parts,
                 std::string_view comment = {}) {
  keys::Writer blob;
  blob.text(type);
  for (const auto &part : parts) {
    blob.string(part);
  }
  return std::string(type) + " " + keys::base64(blob.bytes) +
         (comment.empty() ? "" : " " + std::string(comment));
}

std::vector<uint8_t> bytes(std::string_view text) { return {text.begin(), text.end()}; }

std::string ed25519(uint8_t fill, std::string_view comment = {}) {
  return line("ssh-ed25519", {std::vector<uint8_t>(32, fill)}, comment);
}

void refused(const std::string &text, const char *problem, const char *what) {
  std::string said;
  auto read = ssh::readPublicKey(text, said);
  if (read || (said.find(problem) == std::string::npos)) {
    std::fprintf(stderr, "Remote login: %s was not refused as wanted: %s.\n", what, said.c_str());
    ++failures;
  }
}

void publicKeys() {
  std::string problem;
  auto read = ssh::readPublicKey("  " + ed25519(1, "ada@mac mini") + "\r\n", problem);
  check(read && (read->type == "ssh-ed25519") && (read->comment == "ada@mac mini") &&
            (read->text() == ed25519(1)) && (ssh::kindOf(read->type) == "Ed25519"),
        "a public key was not read");
  auto rsa = [](size_t size) {
    std::vector<uint8_t> modulus(size + 1, 0xff);
    modulus.front() = 0;
    return line("ssh-rsa", {{1, 0, 1}, modulus});
  };
  check(ssh::readPublicKey(rsa(256), problem).has_value(), "an RSA key of 2048 bits was refused");
  check(ssh::readPublicKey(
            line("ecdsa-sha2-nistp384", {bytes("nistp384"), std::vector<uint8_t>(97, 4)}), problem)
            .has_value(),
        "an ECDSA key was refused");
  check(
      ssh::readPublicKey(
          line("sk-ssh-ed25519@openssh.com", {std::vector<uint8_t>(32, 1), bytes("ssh:")}), problem)
          .has_value(),
      "a security key was refused");

  refused("", "no key", "nothing");
  refused("-----BEGIN", "private key", "a private key");
  refused("command=\"date\" " + ed25519(1), "options", "a key with options");
  refused("ssh-dss AAAA", "not a public key", "a DSA key");
  refused(line("ssh-ed25519-cert-v01@openssh.com", {{1}}), "certificate", "a certificate");
  refused(ed25519(1) + "\n" + ed25519(2), "one line", "two keys");
  refused(rsa(128), "1024 bits", "a short RSA key");
  refused(line("ssh-ed25519", {std::vector<uint8_t>(31, 1)}), "damaged", "a short key");
  refused(line("ssh-ed25519", {std::vector<uint8_t>(32, 1), {1}}), "damaged", "a long key");
  refused(line("ecdsa-sha2-nistp256", {bytes("nistp384"), std::vector<uint8_t>(65, 4)}), "damaged",
          "a key naming another curve");
  // The type before the key names another than the key does.
  refused("ssh-rsa" + ed25519(1).substr(std::string_view("ssh-ed25519").size()), "damaged",
          "a key of another type than it says");
}

int run() {
  publicKeys();

  RemoteLogin login;
  check(!login.enabled && !login.tunnels && login.keys().empty(), "a new computer lets some in");

  // A key, kept once: the same key again changes what it may do, not when it was added or used.
  RemoteKey mac{ed25519(1), "Mac mini", kEverything, false, 100};
  check(login.widens(mac, kEverything) && login.keep(mac) && !login.widens(mac, kEverything),
        "a new key was not asked about once");
  check(login.used(mac.key, "192.168.1.20", 200) && !login.used(ed25519(9), "192.168.1.20", 200),
        "a login was not noted for its key alone");
  auto agent = mac;
  agent.name = "Agent on the Mac";
  agent.profile = "Agent";
  check(!login.widens(agent, kEverything) && login.keep(agent) && (login.keys().size() == 1) &&
            (login.keys().front().name == "Agent on the Mac") &&
            (login.keys().front().added == 100) && (login.keys().front().used == 200) &&
            (login.keys().front().from == "192.168.1.20"),
        "a key given less was asked about, or lost when it was used");

  // More than it had is asked about: any profile but from the one that gives everything, and `run`.
  auto inspect = agent;
  inspect.profile = "Inspect";
  auto runs = agent;
  runs.run = true;
  auto renamed = agent;
  renamed.name = "Mac";
  renamed.profile = "agent";
  check(login.widens(mac, kEverything) && login.widens(inspect, kEverything) &&
            login.widens(runs, kEverything) && !login.widens(renamed, kEverything),
        "what gives a key more was not told from what does not");

  // Names a person can read, and no profile is not every profile.
  for (const char *name : {"", " Mac", "Mac ", "Mac\nmini"}) {
    auto unnamed = mac;
    unnamed.key = ed25519(2);
    unnamed.name = name;
    check(!login.keep(unnamed), "a key with an unusable name was kept");
  }
  auto unbounded = mac;
  unbounded.key = ed25519(2);
  unbounded.profile.clear();
  check(!login.keep(unbounded), "a key with no profile was kept");

  // Saved and loaded again as it was.
  login.enabled = true;
  login.tunnels = true;
  RemoteLogin loaded;
  check(loaded.load(login.save()) && loaded.enabled && loaded.tunnels &&
            (loaded.keys() == login.keys()),
        "what was kept did not load as it was saved");

  // A malformed key, one with no profile and one there twice are left out; another shape lets
  // nobody in.
  settings::Value value;
  settings::Diagnostic error;
  auto entry = [](const std::string &key, const char *profile) {
    return R"({"key": ")" + key + R"(", "name": "A", "profile": ")" + profile + R"("})";
  };
  check(
      settings::parseJson(R"({"enabled": true, "keys": [)" + entry(ed25519(1), "Agent") + "," +
                              entry(ed25519(1), kEverything) + "," +
                              entry("ssh-ed25519 AA", "Agent") + "," + entry(ed25519(2), "") + "]}",
                          value, error) &&
          loaded.load(value) && loaded.enabled && !loaded.tunnels && (loaded.keys().size() == 1) &&
          (loaded.keys().front().profile == "Agent") && !loaded.keys().front().run,
      "a malformed key was loaded");
  check(
      !loaded.load(settings::Value(settings::Value::Object{{"enabled", settings::Value(true)}})) &&
          !loaded.enabled && loaded.keys().empty(),
      "a file of another shape was loaded");

  check(login.remove(mac.key) && !login.remove(mac.key) && login.keys().empty(),
        "a key was not removed");
  for (size_t index = 0; index < RemoteLogin::kMostKeys; ++index) {
    check(login.keep({ed25519(static_cast<uint8_t>(index)), "Key", "Agent"}), "a key was not kept");
  }
  check(!login.keep({ed25519(200), "Key", "Agent"}), "more keys than the most were kept");

  check(!remoteItem({}).shown, "the bar had an item with nobody logged in");
  auto item = remoteItem({{7, {}, "Mac", "10.0.0.2", 0}, {9, {}, "Phone", "10.0.0.3", 0}});
  check(item.shown && (item.menus.size() == 1) && (item.menus.front().entries.size() == 4) &&
            (item.menus.front().entries[2].label == "Phone") &&
            (item.menus.front().entries[2].detail == "10.0.0.3") &&
            (sessionOf(item.menus.front().entries[3].identifier) == 9),
        "the bar did not list who is logged in, each with a way to end it");
  check(!sessionOf("session-7") && !sessionOf("end-") && !sessionOf("end-7x"),
        "another entry ended a session");
  return failures;
}
} // namespace
} // namespace desktop::policy

int main() { return desktop::policy::run(); }
