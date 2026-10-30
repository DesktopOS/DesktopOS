/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a person answered about their keys
 *   Desktop Policy Service
 **********************************************************/
#include "keyanswers.h"

#include <algorithm>
#include <tuple>
#include <utility>

namespace desktop::policy {

bool KeyAnswers::load(const settings::Value &value) {
  answers_.clear();
  const auto *list = value.isObject() ? value.find("answers") : nullptr;
  if (!list || !list->isArray()) {
    return false;
  }
  for (const auto &entry : list->asArray()) {
    if (!entry.isObject()) {
      continue;
    }
    const auto *sandbox = entry.find("sandbox");
    const auto *key = entry.find("key");
    const auto *name = entry.find("name");
    const auto *allowed = entry.find("allowed");
    const auto *answered = entry.find("answered");
    if (!sandbox || !sandbox->isString() || sandbox->asString().empty() || !key ||
        !key->isString() || key->asString().empty() || !allowed || !allowed->isBoolean()) {
      continue;
    }
    answer({sandbox->asString(), key->asString(),
            (name && name->isString()) ? name->asString() : std::string(), allowed->asBoolean(),
            (answered && answered->isInteger()) ? answered->asInteger() : 0});
  }
  return true;
}

settings::Value KeyAnswers::save() const {
  settings::Value::Array list;
  for (const auto &answer : answers_) {
    list.emplace_back(settings::Value::Object{
        {"sandbox", settings::Value(answer.sandbox)},
        {"key", settings::Value(answer.key)},
        {"name", settings::Value(answer.name)},
        {"allowed", settings::Value(answer.allowed)},
        {"answered", settings::Value(answer.answered)},
    });
  }
  return settings::Value(settings::Value::Object{{"answers", settings::Value(std::move(list))}});
}

const KeyAnswer *KeyAnswers::find(std::string_view sandbox, std::string_view key) const {
  auto found = std::ranges::find_if(answers_, [&](const KeyAnswer &answer) {
    return (answer.sandbox == sandbox) && (answer.key == key);
  });
  return (found == answers_.end()) ? nullptr : &*found;
}

void KeyAnswers::answer(KeyAnswer answer) {
  forget(answer.sandbox, answer.key);
  answers_.push_back(std::move(answer));
  std::ranges::sort(answers_, [](const KeyAnswer &first, const KeyAnswer &second) {
    return std::tie(first.sandbox, first.name, first.key) <
           std::tie(second.sandbox, second.name, second.key);
  });
}

bool KeyAnswers::forget(std::string_view sandbox, std::string_view key) {
  return std::erase_if(answers_, [&](const KeyAnswer &answer) {
           return (answer.sandbox == sandbox) && (answer.key == key);
         }) != 0;
}
} // namespace desktop::policy
