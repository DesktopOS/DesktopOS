/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a person approved for applications
 *   Desktop Policy Service
 **********************************************************/
#include "approvals.h"

#include "../loader/manifest.h"
#include <algorithm>
#include <ranges>

namespace desktop::policy {
namespace {

// Whether `answer` answers `asked`: the same item, granting at least as much, so that a folder
// answered for reading is asked about again once it is to be written.
bool answers(const Item &answer, const Item &asked) {
  return (answer.kind == asked.kind) && (answer.name == asked.name) &&
         (answer.write || !asked.write);
}

bool answered(const std::vector<Item> &given, const Item &asked) {
  return std::ranges::any_of(given, [&](const Item &answer) { return answers(answer, asked); });
}

// Whether two items name the same thing, whatever access they grant.
bool same(const Item &first, const Item &second) {
  return (first.kind == second.kind) && (first.name == second.name);
}

settings::Value saveItem(const Item &item) {
  switch (item.kind) {
  case Item::Kind::kFolder:
    return settings::Value(settings::Value::Object{{"folder", settings::Value(item.name)},
                                                   {"write", settings::Value(item.write)}});
  case Item::Kind::kUse:
    break;
  }
  return settings::Value(settings::Value::Object{{"uses", settings::Value(item.name)}});
}

// One item as saveItem writes it, or false for anything else, and for a use a person is not asked
// about, which an application has whatever was answered.
bool loadItem(const settings::Value &value, Item &item) {
  if (!value.isObject()) {
    return false;
  }
  if (const auto *use = value.find("uses")) {
    if (!use->isString() || (value.asObject().size() != 1) ||
        ((loader::bundleUse(use->asString()) != loader::BundleUse::kAsked) &&
         (use->asString() != kLinuxControllers) && (use->asString() != loader::kInspectUse))) {
      return false;
    }
    item = {Item::Kind::kUse, use->asString(), false};
    return true;
  }
  const auto *folder = value.find("folder");
  const auto *write = value.find("write");
  if (!folder || !folder->isString() || !filesystem::view::checkPath(folder->asString()) ||
      !write || !write->isBoolean() || (value.asObject().size() != 2)) {
    return false;
  }
  item = {Item::Kind::kFolder, folder->asString(), write->asBoolean()};
  return true;
}

void loadItems(const settings::Value *list, std::vector<Item> &into) {
  if (!list || !list->isArray()) {
    return;
  }
  for (const auto &entry : list->asArray()) {
    Item item;
    if (loadItem(entry, item)) {
      into.push_back(std::move(item));
    }
  }
}

settings::Value saveItems(const std::vector<Item> &items) {
  settings::Value::Array list;
  for (const auto &item : items) {
    list.push_back(saveItem(item));
  }
  return settings::Value(std::move(list));
}
} // namespace

std::vector<Item> itemsOf(const loader::Declaration &declaration) {
  std::vector<Item> items;
  for (const auto &entry : declaration.uses) {
    if (loader::bundleUse(entry) == loader::BundleUse::kAsked) {
      items.push_back({Item::Kind::kUse, entry, false});
    }
  }
  for (const auto &folder : declaration.files) {
    items.push_back({Item::Kind::kFolder, folder.path, folder.write});
  }
  return items;
}

std::vector<Item> itemsOf(const loader::Declaration &declaration, const loader::LinuxTool &tool) {
  auto items = itemsOf(declaration);
  if (!tool.desktop.empty()) {
    items.push_back({Item::Kind::kUse, std::string(loader::kInspectUse), false});
  }
  return items;
}

bool Approvals::load(const settings::Value &value) {
  reviews_.clear();
  const auto *applications = value.isObject() ? value.find("applications") : nullptr;
  if (!applications || !applications->isObject()) {
    return false;
  }
  for (const auto &[application, kept] : applications->asObject()) {
    if (application.empty() || !kept.isObject()) {
      continue;
    }
    Review review;
    loadItems(kept.find("approved"), review.approved);
    loadItems(kept.find("declined"), review.declined);
    if (const auto *stamp = kept.find("stamp"); stamp && stamp->isString()) {
      review.stamp = stamp->asString();
    }
    reviews_.insert_or_assign(application, std::move(review));
  }
  return true;
}

settings::Value Approvals::save() const {
  settings::Value::Object applications;
  for (const auto &[application, review] : reviews_) {
    settings::Value::Object kept{
        {"approved", saveItems(review.approved)},
        {"declined", saveItems(review.declined)},
    };
    if (!review.stamp.empty()) {
      kept.emplace_back("stamp", settings::Value(review.stamp));
    }
    applications.emplace_back(application, settings::Value(std::move(kept)));
  }
  return settings::Value(
      settings::Value::Object{{"applications", settings::Value(std::move(applications))}});
}

const Review *Approvals::find(std::string_view application) const {
  auto found = reviews_.find(application);
  return (found == reviews_.end()) ? nullptr : &found->second;
}

std::vector<Item> Approvals::unanswered(std::string_view application,
                                        const std::vector<Item> &declared) const {
  const auto *review = find(application);
  if (!review) {
    return declared;
  }
  std::vector<Item> left;
  for (const auto &item : declared) {
    if (!answered(review->approved, item) && !answered(review->declined, item)) {
      left.push_back(item);
    }
  }
  return left;
}

std::vector<Item> Approvals::approved(std::string_view application,
                                      const std::vector<Item> &declared) const {
  const auto *review = find(application);
  std::vector<Item> granted;
  if (!review) {
    return granted;
  }
  for (const auto &item : declared) {
    if (answered(review->approved, item)) {
      granted.push_back(item);
    }
  }
  return granted;
}

void Approvals::answer(const std::string &application, const std::vector<Item> &approved,
                       const std::vector<Item> &declined) {
  auto &review = reviews_[application];
  auto replace = [&](const Item &item, std::vector<Item> &into) {
    std::erase_if(review.approved, [&](const Item &held) { return same(held, item); });
    std::erase_if(review.declined, [&](const Item &held) { return same(held, item); });
    into.push_back(item);
  };
  for (const auto &item : approved) {
    replace(item, review.approved);
  }
  for (const auto &item : declined) {
    replace(item, review.declined);
  }
}

void Approvals::approveFolder(const std::string &application, const std::string &path, bool write) {
  auto &review = reviews_[application];
  auto held = [&](const Item &item) {
    return (item.kind == Item::Kind::kFolder) && filesystem::view::same(item.name, path);
  };
  write = write || std::ranges::any_of(review.approved,
                                       [&](const Item &item) { return held(item) && item.write; });
  std::erase_if(review.approved, held);
  std::erase_if(review.declined, held);
  review.approved.push_back({Item::Kind::kFolder, path, write});
}

bool Approvals::revoke(std::string_view application, const Item &item) {
  auto found = reviews_.find(application);
  if (found == reviews_.end()) {
    return false;
  }
  auto &review = found->second;
  auto held = std::ranges::find(review.approved, item);
  if (held == review.approved.end()) {
    return false;
  }
  review.approved.erase(held);
  review.declined.push_back(item);
  return true;
}

bool Approvals::forget(std::string_view application) {
  auto found = reviews_.find(application);
  if (found == reviews_.end()) {
    return false;
  }
  reviews_.erase(found);
  return true;
}

std::string Approvals::stampOf(std::string_view application) const {
  const auto *review = find(application);
  return review ? review->stamp : std::string();
}

void Approvals::keepStamp(const std::string &application, std::string stamp) {
  reviews_[application].stamp = std::move(stamp);
}
} // namespace desktop::policy
