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
} // namespace

int main() {
  testNames();
  testNameFor();
  testStore();
  if (failures) {
    fprintf(stderr, "%d key store check(s) failed.\n", failures);
    return 1;
  }
  return 0;
}
