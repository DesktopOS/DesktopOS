/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Approval tests
 *   Desktop Policy Service
 **********************************************************/
#include "approvals.h"

#include "../loader/manifest.h"
#include <stdio.h>

namespace {

using desktop::policy::Approvals;
using desktop::policy::Item;
using Kind = desktop::policy::Item::Kind;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

constexpr const char *kDoom = "/User/Apps/Doom/Doom";

desktop::loader::Declaration doom() {
  desktop::loader::Declaration declaration;
  declaration.program = "Doom";
  declaration.uses = {"windows", "vfs", "network:internet", "devices:gpu"};
  declaration.jit = true;
  declaration.files = {{"/Home/Doom", false}};
  return declaration;
}

// The baseline is never asked about; the rest is, in the order declared.
void testItems() {
  auto items = desktop::policy::itemsOf(doom());
  check(items == std::vector<Item>{{Kind::kUse, "windows", false},
                                   {Kind::kUse, "network:internet", false},
                                   {Kind::kUse, "devices:gpu", false},
                                   {Kind::kJit, {}, false},
                                   {Kind::kFolder, "/Home/Doom", false}},
        "items are the uses but the baseline, jit and the folders");
}

// An application never reviewed has everything to answer and nothing approved; once answered,
// nothing, until an update declares more.
void testAnswers() {
  Approvals approvals;
  auto declared = desktop::policy::itemsOf(doom());
  check(approvals.unanswered(kDoom, declared) == declared, "everything is asked at first");
  check(approvals.approved(kDoom, declared).empty(), "nothing is approved at first");

  approvals.answer(kDoom, {declared[0], declared[2], declared[3], declared[4]}, {declared[1]});
  check(approvals.unanswered(kDoom, declared).empty(), "nothing is asked once answered");
  check(approvals.approved(kDoom, declared) ==
            std::vector<Item>{declared[0], declared[2], declared[3], declared[4]},
        "what was approved is approved");

  // An update writing the folder it read, and reaching the local network.
  auto update = doom();
  update.files = {{"/Home/Doom", true}};
  update.uses.push_back("network:local");
  auto items = desktop::policy::itemsOf(update);
  check(approvals.unanswered(kDoom, items) ==
            std::vector<Item>{{Kind::kUse, "network:local", false},
                              {Kind::kFolder, "/Home/Doom", true}},
        "an update asks only what is new, a folder now written among it");
  check(approvals.approved(kDoom, items).size() == 3,
        "the folder read is not approved for writing");
  approvals.answer(kDoom, {{Kind::kFolder, "/Home/Doom", true}}, {{Kind::kUse, "network:local"}});
  check(approvals.unanswered(kDoom, items).empty(), "and nothing once those are answered");
  check(approvals.approved(kDoom, declared).size() == 4,
        "a folder approved for writing is approved for reading");

  check(approvals.revoke(kDoom, {Kind::kUse, "devices:gpu", false}), "an approval is revoked");
  check(!approvals.revoke(kDoom, {Kind::kUse, "devices:gpu", false}), "and only once");
  check(approvals.unanswered(kDoom, items).empty(), "a revoked item is not asked again");
  check(approvals.approved(kDoom, items).size() == 3, "and is not approved");
  check(approvals.forget(kDoom) && approvals.unanswered(kDoom, items) == items,
        "forgetting asks everything again");
}

// What is saved loads as it was; a malformed item is left out and the rest kept.
void testSaving() {
  Approvals approvals;
  auto declared = desktop::policy::itemsOf(doom());
  approvals.answer(kDoom, {declared[0], declared[3], declared[4]}, {declared[1], declared[2]});
  approvals.answer("/User/Apps/Tool/Tool", {{Kind::kEverything, {}, false}}, {});
  Approvals loaded;
  check(loaded.load(approvals.save()) && (loaded.all() == approvals.all()),
        "what is saved loads as it was");

  using desktop::settings::Value;
  Value value(Value::Object{
      {"applications",
       Value(Value::Object{
           {kDoom, Value(Value::Object{
                       {"approved", Value(Value::Array{
                                        Value(Value::Object{{"uses", Value("windows")}}),
                                        Value(Value::Object{{"uses", Value("")}}),
                                        Value(Value::Object{{"folder", Value("relative")},
                                                            {"write", Value(true)}}),
                                        Value(Value::Object{{"jit", Value(false)}}),
                                    })},
                   })},
       })},
  });
  check(loaded.load(value) && loaded.find(kDoom) &&
            (loaded.find(kDoom)->approved == std::vector<Item>{{Kind::kUse, "windows", false}}) &&
            loaded.find(kDoom)->declined.empty(),
        "malformed items are left out");
  check(!loaded.load(Value(Value::Array{})), "a file of another shape is refused");
}
} // namespace

int main() {
  testItems();
  testAnswers();
  testSaving();
  if (failures) {
    fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  printf("policy approvals: ok\n");
  return 0;
}
