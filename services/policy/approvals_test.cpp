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
  declaration.uses = {"windows", "vfs", "network:internet", "wireless", "keys:ssh"};
  declaration.jit = true;
  declaration.files = {{"/Home/Doom", false}};
  return declaration;
}

// Only what reaches beyond the application is asked about, uses then folders, in the order
// declared; the rest, `jit` among it, is given as declared.
void testItems() {
  auto items = desktop::policy::itemsOf(doom());
  check(items == std::vector<Item>{{Kind::kUse, "network:internet", false},
                                   {Kind::kUse, "wireless", false},
                                   {Kind::kFolder, "/Home/Doom", false}},
        "items are the uses a person is asked about and the folders");
  auto declared = items;
  desktop::loader::LinuxTool tool;
  check(desktop::policy::itemsOf(doom(), tool) == declared, "a Linux tool is asked about the same");
  tool.desktop = "Inspect";
  declared.push_back({Kind::kUse, "vms:inspect", false});
  check(desktop::policy::itemsOf(doom(), tool) == declared, "and about the profile it asks for");
}

// An application never reviewed has everything to answer and nothing approved; once answered,
// nothing, until an update declares more.
void testAnswers() {
  Approvals approvals;
  auto declared = desktop::policy::itemsOf(doom());
  check(approvals.unanswered(kDoom, declared) == declared, "everything is asked at first");
  check(approvals.approved(kDoom, declared).empty(), "nothing is approved at first");

  approvals.answer(kDoom, {declared[1], declared[2]}, {declared[0]});
  check(approvals.unanswered(kDoom, declared).empty(), "nothing is asked once answered");
  check(approvals.approved(kDoom, declared) == std::vector<Item>{declared[1], declared[2]},
        "what was approved is approved");

  // An update writing the folder it read, reaching the local network and playing sound, which is
  // not asked about.
  auto update = doom();
  update.files = {{"/Home/Doom", true}};
  update.uses.push_back("network:local");
  update.uses.push_back("audio");
  auto items = desktop::policy::itemsOf(update);
  check(approvals.unanswered(kDoom, items) ==
            std::vector<Item>{{Kind::kUse, "network:local", false},
                              {Kind::kFolder, "/Home/Doom", true}},
        "an update asks only what is new, a folder now written among it");
  check(approvals.approved(kDoom, items).size() == 1,
        "the folder read is not approved for writing");
  approvals.answer(kDoom, {{Kind::kFolder, "/Home/Doom", true}}, {{Kind::kUse, "network:local"}});
  check(approvals.unanswered(kDoom, items).empty(), "and nothing once those are answered");
  check(approvals.approved(kDoom, declared).size() == 2,
        "a folder approved for writing is approved for reading");

  check(approvals.revoke(kDoom, {Kind::kUse, "wireless", false}), "an approval is revoked");
  check(!approvals.revoke(kDoom, {Kind::kUse, "wireless", false}), "and only once");
  check(approvals.unanswered(kDoom, items).empty(), "a revoked item is not asked again");
  check(approvals.approved(kDoom, items).size() == 1, "and is not approved");
  check(approvals.forget(kDoom) && approvals.unanswered(kDoom, items) == items,
        "forgetting asks everything again");
}

// A folder chosen in a file dialog is approved whatever was answered about it, and one approved to
// change stays so when it is chosen to read.
void testChosenFolders() {
  Approvals approvals;
  const Item network{Kind::kUse, "network:local", false};
  approvals.answer(kDoom, {network}, {{Kind::kFolder, "/Home/Maps", true}});
  approvals.approveFolder(kDoom, "/Home/Maps", false);
  const auto *review = approvals.find(kDoom);
  check((review->approved == std::vector<Item>{network, {Kind::kFolder, "/Home/Maps", false}}) &&
            review->declined.empty(),
        "a folder declined is approved once chosen, to read");
  approvals.approveFolder(kDoom, "/Home/maps", true);
  check(review->approved == std::vector<Item>{network, {Kind::kFolder, "/Home/maps", true}},
        "and to change once chosen for that, held once whatever its capitals");
  approvals.approveFolder(kDoom, "/Home/maps", false);
  check(review->approved == std::vector<Item>{network, {Kind::kFolder, "/Home/maps", true}},
        "and still to change once chosen to read");
}

// What is saved loads as it was; a malformed item, or one a person is no longer asked about, is
// left out and the rest kept.
void testSaving() {
  Approvals approvals;
  auto declared = desktop::policy::itemsOf(doom());
  approvals.answer(kDoom, {declared[0], declared[2]}, {declared[1]});
  approvals.answer("/User/Apps/Tool/Tool", {}, {{Kind::kUse, "network:local", false}});
  approvals.answer("/User/Apps/Linux/Linux",
                   {{Kind::kUse, desktop::policy::kLinuxControllers, false}}, {});
  Approvals loaded;
  check(loaded.load(approvals.save()) && (loaded.all() == approvals.all()),
        "what is saved loads as it was");

  using desktop::settings::Value;
  Value value(Value::Object{
      {"applications",
       Value(Value::Object{
           {kDoom, Value(Value::Object{
                       {"approved", Value(Value::Array{
                                        Value(Value::Object{{"uses", Value("network:local")}}),
                                        Value(Value::Object{{"uses", Value("")}}),
                                        Value(Value::Object{{"uses", Value("windows")}}),
                                        Value(Value::Object{{"folder", Value("relative")},
                                                            {"write", Value(true)}}),
                                        Value(Value::Object{{"jit", Value(true)}}),
                                    })},
                   })},
       })},
  });
  check(loaded.load(value) && loaded.find(kDoom) &&
            (loaded.find(kDoom)->approved ==
             std::vector<Item>{{Kind::kUse, "network:local", false}}) &&
            loaded.find(kDoom)->declined.empty(),
        "malformed items and those not asked about are left out");
  check(!loaded.load(Value(Value::Array{})), "a file of another shape is refused");
}

// A stamp is kept with or without answers, loads as it was saved, outlives answering and goes when
// the answers are forgotten.
void testStamps() {
  Approvals approvals;
  auto declared = desktop::policy::itemsOf(doom());
  check(approvals.stampOf(kDoom).empty(), "nothing is stamped at first");
  approvals.keepStamp(kDoom, "first");
  check((approvals.stampOf(kDoom) == "first") &&
            (approvals.unanswered(kDoom, declared) == declared),
        "a stamp alone answers nothing");
  approvals.answer(kDoom, {declared[0]}, {});
  check(approvals.stampOf(kDoom) == "first", "answering keeps the stamp");
  Approvals loaded;
  check(loaded.load(approvals.save()) && (loaded.stampOf(kDoom) == "first") &&
            (loaded.all() == approvals.all()),
        "a stamp loads as it was saved");
  approvals.keepStamp(kDoom, "second");
  check(approvals.stampOf(kDoom) == "second", "a later stamp replaces it");
  check(approvals.forget(kDoom) && approvals.stampOf(kDoom).empty(),
        "forgetting the answers forgets the stamp");
}
} // namespace

int main() {
  testItems();
  testAnswers();
  testChosenFolders();
  testSaving();
  testStamps();
  if (failures) {
    fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  printf("policy approvals: ok\n");
  return 0;
}
