/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Settings a program proposes to change
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include <settings/registry.h>
#include <settings/value.h>
#include <string>
#include <vector>

// The settings a program that may not write them asks a person to change (Policy.propose): which
// may be proposed, what the sheet says of each, and writing them. See
// services/policy.md#proposed-settings.
namespace desktop::policy {

// One setting as the program proposes it: its key, as Settings names it, and its value as text.
struct Proposed {
  std::string key;
  std::string value;
};

// One that may be changed, as the sheet shows it.
struct Change {
  // The domain, the setting's path in it, and the value.
  std::string domain;
  std::string path;
  settings::Value value;

  // What the setting is, such as "Mouse > Pointer speed", its value now and the one proposed, each
  // in the words of its schema.
  std::string title;
  std::string from;
  std::string to;
};

// The most settings one sheet asks about, and the longest text one may be given.
inline constexpr size_t kMostProposed = 10;
inline constexpr size_t kMostProposedText = 80;

// Reads what is proposed into `changes`, leaving out settings that have the value already. False,
// with `problem` a sentence for the person who runs the program, for one that may not be proposed
// or a value its schema does not accept.
//
// A setting may be proposed where its domain's schema says `"x-proposable": true` and nothing on
// the way to it says false, and only a single value: a setting of its own, or one in an entry of a
// map that is there already.
bool readProposed(const settings::Roots &roots, const std::vector<Proposed> &proposed,
                  std::vector<Change> &changes, std::string &problem);

// Writes them, each domain's together. False, with `problem`, where one could not be.
bool makeChanges(const settings::Roots &roots, const std::vector<Change> &changes,
                 std::string &problem);
} // namespace desktop::policy
