/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Settings a program proposes to change
 *   Desktop Policy Service
 **********************************************************/
#include "proposals.h"

#include <algorithm>
#include <memory>
#include <settings/path.h>
#include <settings/store.h>
#include <ui/settings/text.h>
#include <unistd.h>
#include <utility>
#include <window/status.h>

namespace desktop::policy {
namespace {

using settings::Diagnostic;
using settings::Store;
using settings::Value;

// The annotation a schema says with whether its settings may be proposed. Only the system's domains
// are read, since a bundle writes its own schema.
constexpr const char *kProposable = "x-proposable";
constexpr std::string_view kSystem = "system";

// A setting's schema nodes, from its domain's to its own.
struct Described {
  std::string domain;
  std::vector<std::string> names;
  std::vector<const Value *> nodes;
};

const Value *texted(const Value &node, std::string_view name) {
  const auto *found = node.find(name);
  return found && found->isString() ? found : nullptr;
}

// The domain that owns the setting `names` leads to: the longest that has a schema. Leaves the
// names below it.
std::unique_ptr<Store> ownerOf(const settings::Roots &roots, std::vector<std::string> &names,
                               std::string &domain) {
  if (names.empty() || (names[0] != kSystem)) {
    return nullptr;
  }
  for (auto count = names.size() - 1; count >= 2; --count) {
    domain = settings::path::join({names.begin(), names.begin() + static_cast<ptrdiff_t>(count)});
    if (settings::domain::pathFor(domain).empty() ||
        access(settings::domain::schemaFile(roots, domain).c_str(), F_OK)) {
      continue;
    }
    names.erase(names.begin(), names.begin() + static_cast<ptrdiff_t>(count));
    Diagnostic error;
    return settings::domain::open(roots, domain, error);
  }
  return nullptr;
}

// Whether text can be shown on a sheet as it is: nothing that breaks a line, hides or reorders the
// rest of it, and not more than there is room for.
bool showable(std::string_view text) { return window::statusText(text, kMostProposedText) == text; }

// A value in the words of the setting `node` describes.
std::string wordsFor(const Value &node, const Value *value) {
  if (!value) {
    return "not set";
  }
  if (const auto *choices = node.find("enum"); choices && choices->isArray()) {
    const auto *titles = node.find("x-ui-enum-titles");
    const auto &listed = choices->asArray();
    for (size_t index = 0; titles && titles->isArray() && (index < listed.size()); ++index) {
      if ((listed[index] == *value) && (index < titles->asArray().size())) {
        return titles->asArray()[index].asString();
      }
    }
  }
  if (value->isBoolean()) {
    return value->asBoolean() ? "on" : "off";
  }
  if (value->isString()) {
    return "\u201c" + value->asString() + "\u201d";
  }
  auto text = settings::text::format(*value);
  if (const auto *unit = texted(node, "x-ui-unit")) {
    const auto &name = unit->asString();
    text += ((name == "%") || (name == "x")) ? name : " " + name;
  }
  return text;
}

// The store of `domain` with its part of `changes` made, if its schema accepts them, or null with
// `error`.
std::unique_ptr<Store> storeWith(const settings::Roots &roots, const std::string &domain,
                                 const std::vector<Change> &changes, Diagnostic &error) {
  std::vector<settings::SettingUpdate> updates;
  for (const auto &change : changes) {
    if (change.domain == domain) {
      updates.push_back({change.path, change.value});
    }
  }
  auto store = settings::domain::open(roots, domain, error);
  return store && store->setMany(updates, error) ? std::move(store) : nullptr;
}

std::vector<std::string> domainsOf(const std::vector<Change> &changes) {
  std::vector<std::string> domains;
  for (const auto &change : changes) {
    if (!std::ranges::contains(domains, change.domain)) {
      domains.push_back(change.domain);
    }
  }
  return domains;
}
} // namespace

bool readProposed(const settings::Roots &roots, const std::vector<Proposed> &proposed,
                  std::vector<Change> &changes, std::string &problem) {
  changes.clear();
  if (proposed.empty()) {
    problem = "No settings are named.";
    return false;
  }
  if (proposed.size() > kMostProposed) {
    problem = "Propose up to " + std::to_string(kMostProposed) + " settings at once.";
    return false;
  }
  for (const auto &each : proposed) {
    std::vector<std::string> names;
    std::string domain;
    auto store = settings::path::split(each.key, names) ? ownerOf(roots, names, domain) : nullptr;
    auto path = settings::path::join(names);
    const auto *node = store ? store->schema().node(path) : nullptr;
    if (!node) {
      problem = each.key + " is not a system setting.";
      return false;
    }

    // Everything on the way to it, which says what it is and whether it may be proposed.
    const auto &document = store->schema().document();
    const auto *marked = document.find(kProposable);
    auto proposable = marked && marked->isBoolean() && marked->asBoolean();
    const auto *titled = texted(document, "title");
    auto title = titled ? titled->asString() : domain;
    auto there = true;
    std::string way;
    const auto *holder = &document;
    for (size_t index = 0; index < names.size(); ++index) {
      const auto *named = holder->find("properties");
      auto entry = !named || !named->find(names[index]);
      way = settings::path::join(way, names[index]);
      holder = store->schema().node(way);
      if (!holder) {
        problem = each.key + " is not a system setting.";
        return false;
      }
      if (const auto *refused = holder->find(kProposable)) {
        proposable = proposable && refused->isBoolean() && refused->asBoolean();
      }
      const auto *words = entry ? nullptr : texted(*holder, "title");
      title += " > " + (words ? words->asString() : names[index]);
      // The name of an entry is not the schema's, so one a program made up is not shown.
      there = there && (!entry || (store->get(way) && showable(names[index])));
    }
    const auto *type = texted(*node, "type");
    auto single = !node->find("properties") && !node->find("additionalProperties") &&
                  (!type || ((type->asString() != "object") && (type->asString() != "array")));
    if (!proposable || !single || store->schema().readOnly(path)) {
      problem = each.key + " cannot be proposed. Only a person can change it.";
      return false;
    }
    if (!there) {
      problem = each.key + " is not there to change.";
      return false;
    }
    if (std::ranges::any_of(changes, [&](const Change &change) {
          return (change.domain == domain) && (change.path == path);
        })) {
      problem = each.key + " is named twice.";
      return false;
    }

    Value value;
    if (!settings::text::parse(each.value, type ? std::string_view(type->asString()) : "", value) ||
        value.isObject() || value.isArray() || !showable(each.value)) {
      problem = each.key + " cannot be \"" + window::statusText(each.value) + "\".";
      return false;
    }
    const auto *now = store->get(path);
    if (now && (*now == value)) {
      continue;
    }
    Change change{domain, path, value, title, wordsFor(*node, now), wordsFor(*node, &value)};
    Diagnostic error;
    if (!storeWith(roots, domain, {change}, error)) {
      problem = each.key + ": " + error.message + ".";
      return false;
    }
    changes.push_back(std::move(change));
  }

  // And together, as they are written.
  for (const auto &domain : domainsOf(changes)) {
    Diagnostic error;
    if (!storeWith(roots, domain, changes, error)) {
      problem = domain + ": " + error.message + ".";
      return false;
    }
  }
  return true;
}

bool makeChanges(const settings::Roots &roots, const std::vector<Change> &changes,
                 std::string &problem) {
  for (const auto &domain : domainsOf(changes)) {
    // Read again, so that nothing written while the person was asked is lost.
    Diagnostic error;
    auto store = storeWith(roots, domain, changes, error);
    if (!store || !store->save(error)) {
      problem = error.format();
      return false;
    }
  }
  return true;
}
} // namespace desktop::policy
