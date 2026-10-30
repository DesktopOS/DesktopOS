/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a person answered about their keys
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include <cstdint>
#include <settings/value.h>
#include <string>
#include <string_view>
#include <vector>

// What a person answered the first time a confined program asked to use one of their keys, kept
// apart from the sheet and from the file it is saved in, so the rules are tested on the build
// machine. See services/policy.md#keys.
namespace desktop::policy {

// One answer: whether programs in a sandbox may use a key.
struct KeyAnswer {
  // The sandbox, as its private /tmp is named: a profile's name, or app-<program> for an opened
  // application.
  std::string sandbox;

  // The key, as the key agent identifies it, such as ssh: and an SSH key's fingerprint, which a
  // rename leaves alone.
  std::string key;

  // What the person calls the key, as when it was answered.
  std::string name;

  bool allowed = false;

  // When it was answered, in seconds since the epoch.
  int64_t answered = 0;

  bool operator==(const KeyAnswer &) const = default;
};

class KeyAnswers {
public:
  // Replaces what is held with the answers in `value`, as save() writes them, leaving out any that
  // is malformed. False if `value` is not that shape at all.
  bool load(const settings::Value &value);
  settings::Value save() const;

  const KeyAnswer *find(std::string_view sandbox, std::string_view key) const;

  // Records an answer, replacing an earlier one for the same sandbox and key.
  void answer(KeyAnswer answer);

  // Forgets the answer for `sandbox` and `key`, so the next use asks again. False if there was
  // none.
  bool forget(std::string_view sandbox, std::string_view key);

  // Every answer, ordered by sandbox and then by the key's name.
  const std::vector<KeyAnswer> &all() const { return answers_; }

private:
  std::vector<KeyAnswer> answers_;
};
} // namespace desktop::policy
