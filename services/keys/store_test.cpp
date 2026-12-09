/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Key store tests
 *   Desktop Key Agent
 **********************************************************/
#include "store.h"

#include <stdio.h>

namespace {

using desktop::keys::KeptKey;
using desktop::keys::Store;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

// A name can be written in a scope and on a command line.
void testNames() {
  using desktop::keys::checkName;
  check(checkName("github") && checkName("andrew@laptop") && checkName("id_ed25519") &&
            checkName("a.b+c-d"),
        "ordinary names are names");
  check(!checkName("") && !checkName(".hidden") && !checkName("-flag") && !checkName("a/b") &&
            !checkName("a:b") && !checkName("a b") && !checkName(std::string(65, 'a')),
        "a name holds nothing a scope or a command line would misread");
}

// A key added by the protocol is named from its comment, and kept apart from those already held.
void testNameFor() {
  using desktop::keys::nameFor;
  check(nameFor("andrew@laptop", {}) == "andrew@laptop", "a comment that is a name is kept");
  check(nameFor("/User/Home/.ssh/id_ed25519", {}) == "id_ed25519",
        "a path's last component names the key");
  check(nameFor("my key", {}) == "my-key", "what a name may not hold is replaced");
  check(nameFor("", {}) == "key", "a key with no comment is called key");
  check(nameFor("github", {"github"}) == "github-2", "a name in use gets a number");
  check(nameFor("github", {"GitHub", "github-2"}) == "github-3",
        "names are compared ignoring case");
}

// The store keeps what it was given, refuses what is not a record, and forgets keys that expired.
void testStore() {
  Store store;
  check(store.keep({"github", "c2VjcmV0", 10}), "a key is kept");
  check(store.keep({"work", "b3RoZXI=", 20, 100, true}), "a key with constraints is kept");
  check(!store.keep({"not a name", "eA==", 30}), "a key with a bad name is refused");
  check(store.names() == std::vector<std::string>{"github", "work"}, "keys are in name order");

  Store reread;
  check(reread.load(store.save()) && (reread.keys() == store.keys()), "the store reads back");

  check(store.rename("GitHub", "personal") && store.find("personal") && !store.find("github"),
        "a key is renamed");
  check(!store.rename("personal", "work") && !store.rename("nothing", "x") &&
            !store.rename("personal", "a/b"),
        "a rename onto another key, of no key or to a bad name is refused");

  check(!store.expire(99) && store.expire(100) && !store.find("work"),
        "a key is forgotten when it expires");
  check(store.remove("personal") && store.keys().empty(), "a key is removed");

  desktop::settings::Value::Array list;
  list.emplace_back(desktop::settings::Value::Object{{"name", desktop::settings::Value("a")},
                                                     {"secret", desktop::settings::Value("eA==")}});
  list.emplace_back(desktop::settings::Value::Object{{"name", desktop::settings::Value("A")},
                                                     {"secret", desktop::settings::Value("eQ==")}});
  list.emplace_back(desktop::settings::Value::Object{{"name", desktop::settings::Value("b")}});
  desktop::settings::Value value(
      desktop::settings::Value::Object{{"ssh", desktop::settings::Value(std::move(list))}});
  check(reread.load(value) && (reread.names() == std::vector<std::string>{"a"}),
        "a repeated name and a record without a key are skipped");
  check(!reread.load(desktop::settings::Value("nothing")), "something that is no store is refused");
}
// Passwords are found as Git's helper protocol asks: by protocol and host, a path kept or none, and
// a user name only if one is asked for.
void testPasswords() {
  using desktop::keys::KeptPassword;
  Store store;
  check(store.keepPassword({"https", "example.com", "", "andrew", "one", 1}), "a password is kept");
  check(store.keepPassword({"https", "example.com", "team/repo", "andrew", "two", 2}),
        "a password for a path is kept beside one for none");
  check(!store.keepPassword({"https", "example.com", "", "", "three"}) &&
            !store.keepPassword({"https", "example.com", "", "andrew", ""}) &&
            !store.keepPassword({"https", "exa/mple.com", "", "andrew", "x"}) &&
            !store.keepPassword({"https", "example.com", "", "and\nrew", "x"}),
        "a login without a user name or password, or with what Git could not carry, is refused");

  auto found = [&](KeptPassword request) {
    const auto *login = store.findPassword(request);
    return login ? login->password : std::string();
  };
  check(found({"https", "EXAMPLE.com", "", ""}) == "one", "a host matches ignoring case");
  check(found({"https", "example.com", "team/repo", ""}) == "two",
        "the password kept for a path is preferred");
  check(found({"https", "example.com", "other", "andrew"}) == "one",
        "the password kept for no path answers for any");
  check(found({"http", "example.com", "", ""}).empty() &&
            found({"https", "example.com", "", "someone"}).empty() &&
            found({"https", "example.com:8443", "", ""}).empty(),
        "another protocol, user name or port finds nothing");

  Store reread;
  check(reread.load(store.save()) && (reread.passwords() == store.passwords()),
        "passwords read back");
  check(store.forgetPassword({"https", "example.com", "", "andrew"}) &&
            !store.forgetPassword({"https", "example.com", "", "andrew"}) &&
            (found({"https", "example.com", "", ""}).empty()),
        "a password is forgotten once");

  // Wi-Fi keys, by the network's name in bytes.
  desktop::keys::KeptWirelessKey network{{'h', 'o', 'm', 'e'}, std::vector<uint8_t>(32, 7), 3};
  check(store.keepWirelessKey(network) &&
            !store.keepWirelessKey({{'h', 'o', 'm', 'e'}, std::vector<uint8_t>(31, 7)}) &&
            !store.keepWirelessKey({{}, std::vector<uint8_t>(32, 7)}) &&
            !store.keepWirelessKey({std::vector<uint8_t>(33, 'x'), std::vector<uint8_t>(32, 7)}),
        "a network's key is kept, and one of another size or a name too long or empty refused");
  Store networks;
  check(networks.load(store.save()) && (networks.wirelessKeys() == store.wirelessKeys()),
        "Wi-Fi keys read back");
  check(store.forgetWirelessKey(network.ssid) && !store.forgetWirelessKey(network.ssid) &&
            store.wirelessKeys().empty(),
        "a network's key is forgotten once");

  std::vector<uint8_t> controller(6, 0xda);
  std::vector<uint8_t> peer(7, 0xc0);
  desktop::keys::KeptBluetoothBond bond{controller, peer, std::vector<uint8_t>(40, 9), 4};
  check(store.keepBluetoothBond(bond) &&
            store.keepBluetoothBond({controller, peer, std::vector<uint8_t>(41, 9), 5}) &&
            (store.bluetoothBonds().size() == 1) &&
            !store.keepBluetoothBond({std::vector<uint8_t>(5, 0xda), peer, {1}}) &&
            !store.keepBluetoothBond({controller, std::vector<uint8_t>(6, 0xc0), {1}}) &&
            !store.keepBluetoothBond({controller, peer, {}}),
        "a bond is kept once for its controller and peer, and one misshapen refused");
  Store bonds;
  check(bonds.load(store.save()) && (bonds.bluetoothBonds() == store.bluetoothBonds()),
        "Bluetooth bonds read back");
  check(store.forgetBluetoothBond(controller, peer) &&
            !store.forgetBluetoothBond(controller, peer) && store.bluetoothBonds().empty(),
        "a bond is forgotten once");

  using desktop::keys::hostName;
  check((hostName("example.com:8443") == "example.com") &&
            (hostName("example.com") == "example.com") && (hostName("[::1]:8080") == "[::1]") &&
            (hostName("[::1]") == "[::1]"),
        "a host loses its port");
}

// Secrets, by their application and name, each application's apart from another's.
void testSecrets() {
  using desktop::keys::KeptSecret;
  Store store;
  const std::vector<uint8_t> one(32, 1), two(32, 2);
  check(store.keepSecret({"/User/Apps/Chromium/Chromium", "safe-storage", one, 1}) &&
            store.keepSecret({"Files", "safe-storage", two, 2}),
        "secrets are kept for two applications under one name");
  check(!store.keepSecret({"", "safe-storage", one}) &&
            !store.keepSecret({"Files", "not a name", one}) &&
            !store.keepSecret({"Files", "short", std::vector<uint8_t>(16, 1)}),
        "a secret without an application, with a bad name or of another size is refused");

  const auto *found = store.findSecret("/user/apps/chromium/Chromium", "Safe-Storage");
  check(found && (found->secret == one), "an application and name match ignoring case");
  check(!store.findSecret("/User/Apps/Chromium", "safe-storage") &&
            !store.findSecret("/User/Apps/Chromium/Chromium/x", "safe-storage") &&
            !store.findSecret("Chromium", "safe-storage") &&
            !store.findSecret("/User/Apps/Chromium/Chromium", "other"),
        "another application or name finds nothing");

  Store reread;
  check(reread.load(store.save()) && (reread.secrets() == store.secrets()), "secrets read back");
  check(store.forgetSecret("files", "safe-storage") &&
            !store.forgetSecret("Files", "safe-storage") &&
            !store.findSecret("Files", "safe-storage") &&
            store.findSecret("/User/Apps/Chromium/Chromium", "safe-storage"),
        "a secret is forgotten once, and only its application's");
}

// Applications' keys, by their application and public half.
void testApplicationKeys() {
  using desktop::keys::ApplicationKeyType;
  using desktop::keys::kMostApplicationKeys;
  Store store;
  const std::string application = "/User/Apps/tailscale/tailscale";
  const std::vector<uint8_t> one(32, 1), two(32, 2), secret(32, 3);
  check(
      store.keepApplicationKey(
          {application, ApplicationKeyType::kX25519, "machine", one, secret, 1}) &&
          store.keepApplicationKey(
              {application, ApplicationKeyType::kEd25519, "machine", two, secret, 2}) &&
          store.keepApplicationKey({"Files", ApplicationKeyType::kEd25519, "machine", one, two, 3}),
      "keys are kept under one label, and for two applications");
  check(!store.keepApplicationKey({"", ApplicationKeyType::kEd25519, "key", one, secret}) &&
            !store.keepApplicationKey(
                {"Files", ApplicationKeyType::kEd25519, "not a name", one, secret}) &&
            !store.keepApplicationKey({"Files", ApplicationKeyType::kEd25519, "key", {}, secret}) &&
            !store.keepApplicationKey({"Files", ApplicationKeyType::kEd25519, "key", one, {}}),
        "a key without an application or a half, or with a bad label, is refused");

  const auto *found = store.findApplicationKey("/user/apps/Tailscale/Tailscale", one);
  check(found && (found->type == ApplicationKeyType::kX25519) && (found->secret == secret),
        "an application matches ignoring case");
  check(!store.findApplicationKey("Files", two) && !store.findApplicationKey("tailscale", one) &&
            !store.findApplicationKey(application, std::span(one).first(16)),
        "another application's key, or part of one, finds nothing");

  Store reread;
  check(reread.load(store.save()) && (reread.applicationKeys() == store.applicationKeys()),
        "applications' keys read back");
  check(store.forgetApplicationKey("files", one) && !store.forgetApplicationKey("Files", one) &&
            store.findApplicationKey(application, one),
        "a key is forgotten once, and only its application's");

  for (size_t index = 2; index < kMostApplicationKeys; ++index) {
    std::vector<uint8_t> key(32, 9);
    key[0] = static_cast<uint8_t>(index);
    check(store.keepApplicationKey(
              {application, ApplicationKeyType::kEd25519, "many", std::move(key), secret}),
          "an application has as many keys as it may");
  }
  const std::vector<uint8_t> more(32, 8);
  check(!store.keepApplicationKey(
            {application, ApplicationKeyType::kEd25519, "more", more, secret}) &&
            store.keepApplicationKey(
                {application, ApplicationKeyType::kX25519, "again", one, secret}) &&
            store.keepApplicationKey({"Files", ApplicationKeyType::kEd25519, "more", more, secret}),
        "one key more is refused, but not one replaced or another application's");
}
} // namespace

int main() {
  testNames();
  testNameFor();
  testStore();
  testPasswords();
  testSecrets();
  testApplicationKeys();
  if (failures) {
    fprintf(stderr, "%d key store check(s) failed.\n", failures);
    return 1;
  }
  return 0;
}
