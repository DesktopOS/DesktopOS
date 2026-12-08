/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Choosing the user volume: tests
 *   Desktop Core Program
 **********************************************************/
#include "uservolume.h"

#include <stdio.h>
#include <string>
#include <vector>

// Which volume is mounted at /User is policy, tested on the build machine as naming_test.cpp tests
// mount point names.
namespace {

using desktop::vfs::becomesUserVolume;
using desktop::vfs::chooseUserVolume;
using desktop::vfs::offersUserVolume;
using desktop::vfs::UserCandidate;
using desktop::vfs::UserChoice;
using Outcome = UserChoice::Outcome;

int failures = 0;

const char *outcomeName(Outcome outcome) {
  switch (outcome) {
  case Outcome::kChosen:
    return "chosen";
  case Outcome::kNone:
    return "none";
  case Outcome::kMissing:
    return "missing";
  case Outcome::kAsk:
    return "ask";
  }
  return "?";
}

void expect(const char *what, const UserChoice &got, Outcome outcome, size_t index = 0) {
  if ((got.outcome != outcome) || (got.index != index)) {
    printf("%s: expected %s (%zu), got %s (%zu)\n", what, outcomeName(outcome), index,
           outcomeName(got.outcome), got.index);
    ++failures;
  }
}

void expect(const char *what, bool got, bool wanted) {
  if (got != wanted) {
    printf("%s: expected %s\n", what, wanted ? "true" : "false");
    ++failures;
  }
}

UserCandidate volume(const char *identifier, bool marked, bool booted) {
  return {identifier, marked, booted};
}
} // namespace

int main() {
  const std::optional<std::string> unnamed;
  const std::optional<std::string> none = std::string();

  // A stick, a virtual machine or a network boot: the one data volume, wherever it is.
  expect("the one marked volume", chooseUserVolume(unnamed, {volume("a", true, true)}),
         Outcome::kChosen, 0);
  expect("the one marked volume, elsewhere", chooseUserVolume(unnamed, {volume("a", true, false)}),
         Outcome::kChosen, 0);
  expect("nothing marked",
         chooseUserVolume(unnamed, {volume("a", false, true), volume("b", false, false)}),
         Outcome::kNone);
  expect("nothing at all", chooseUserVolume(unnamed, {}), Outcome::kNone);

  // Several, and the person chooses, starting at the one the system came with.
  expect("the booted volume first",
         chooseUserVolume(unnamed, {volume("other", true, false), volume("mine", true, true),
                                    volume("plain", false, true)}),
         Outcome::kAsk, 1);
  expect("two booted volumes",
         chooseUserVolume(unnamed, {volume("plain", false, true), volume("a", true, true),
                                    volume("a", true, true)}),
         Outcome::kAsk, 1);
  expect("two volumes elsewhere",
         chooseUserVolume(unnamed, {volume("a", true, false), volume("b", true, false)}),
         Outcome::kAsk, 0);

  // user= names one, marked or not, and wherever it is.
  expect("named", chooseUserVolume("b", {volume("a", true, true), volume("b", false, false)}),
         Outcome::kChosen, 1);
  expect("named, missing", chooseUserVolume("c", {volume("a", true, true)}), Outcome::kMissing);
  expect("named twice",
         chooseUserVolume(
             "a", {volume("b", true, true), volume("a", false, false), volume("a", false, true)}),
         Outcome::kAsk, 2);
  expect("user=none", chooseUserVolume(none, {volume("a", true, true)}), Outcome::kNone);

  // At the lock screen: the marked ones, and what user= names.
  expect("marked, offered", offersUserVolume(unnamed, "a", true), true);
  expect("unmarked, not offered", offersUserVolume(unnamed, "a", false), false);
  expect("named, offered", offersUserVolume("a", "a", false), true);
  expect("marked beside the named, offered", offersUserVolume("a", "b", true), true);
  expect("neither, not offered", offersUserVolume("a", "b", false), false);

  // After boot: what user= names, or the volume chosen at boot, come back; nothing else.
  expect("named, arriving", becomesUserVolume("a", "", "a"), true);
  expect("named, another arriving", becomesUserVolume("a", "", "b"), false);
  expect("user=none, arriving", becomesUserVolume(none, "", "a"), false);
  expect("chosen, back again", becomesUserVolume(unnamed, "a", "a"), true);
  expect("another, arriving", becomesUserVolume(unnamed, "a", "b"), false);
  expect("chosen over the named, back again", becomesUserVolume("a", "b", "b"), true);
  expect("the named, with another chosen", becomesUserVolume("a", "b", "a"), false);
  expect("none chosen, arriving", becomesUserVolume(unnamed, "", "a"), false);

  if (failures) {
    printf("%d failure(s)\n", failures);
    return 1;
  }
  return 0;
}
