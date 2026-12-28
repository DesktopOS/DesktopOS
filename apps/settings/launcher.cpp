/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's Launcher page
 *   Desktop Applications
 **********************************************************/
#include "launcher.h"
#include <algorithm>
#include <applications/catalog.h>
#include <applications/identity.h>
#include <map>
#include <settings/launching.h>
#include <settings/pages.h>
#include <settings/registry.h>
#include <settings/store.h>
#include <ui/host.h>
#include <utility>

namespace desktop::settings {

Form::Page LauncherPage::page() {
  return {.name = std::string(pages::kLauncher.name),
          .heading = std::string(pages::kLauncher.heading),
          .replaces = std::string(pages::kLauncher.replaces),
          .view = [this] { return view(); },
          .shown = [this] { load(); },
          .status = [this] { return status_; }};
}

void LauncherPage::load() {
  applications::Catalog catalog;
  catalog.read();
  Diagnostic error;
  auto store = domain::open({}, launching::kDomain, error);
  const auto hidden = launching::hidden(store.get());

  Group system{.name = "System", .applications = {}};
  Group installed{.name = "Installed", .applications = {}};
  std::map<std::string, Group> keepers;
  for (const auto &entry : catalog.entries()) {
    auto identity = entry.identity();
    auto listed = std::make_shared<bool>(!std::ranges::contains(hidden, identity));
    Shown shown{.name = entry.name, .identity = identity, .origin = {}, .listed = listed};
    if (entry.kept.empty()) {
      (entry.bundle.empty() ? system : installed).applications.push_back(std::move(shown));
      continue;
    }
    auto program = applications::programOf(identity);
    if (applications::isLinux(program)) {
      shown.origin = entry.kept;
    }
    auto &group = keepers[program];
    group.name = catalog.titleOf(program);
    group.applications.push_back(std::move(shown));
  }

  groups_.clear();
  for (auto *group : {&system, &installed}) {
    if (!group->applications.empty()) {
      groups_.push_back(std::move(*group));
    }
  }
  for (auto &[program, group] : keepers) {
    groups_.push_back(std::move(group));
  }
  status_ = store ? "" : "Could not read the launcher settings: " + error.format();
  if (host_) {
    host_->invalidate();
  }
}

void LauncherPage::save(const Shown &application) {
  Diagnostic error;
  auto store = domain::open({}, launching::kDomain, error);
  if (store && launching::show(*store, application.identity, *application.listed, error) &&
      store->save(error)) {
    status_ = "Saved.";
  } else {
    status_ = "Could not save the launcher settings: " + error.format();
  }
  if (host_) {
    host_->invalidate();
  }
}

std::vector<ui::Element> LauncherPage::view() {
  using namespace ui;
  std::vector<Element> sections;
  sections.push_back(paragraph("launcher-introduction",
                               "Choose the applications the launcher lists. Shift+Delete "
                               "in the launcher hides the selected one."));
  for (size_t group = 0; group < groups_.size(); ++group) {
    const auto &[name, applications] = groups_[group];
    auto key = "launcher-" + std::to_string(group);
    std::vector<Element> parts;
    parts.push_back(label(key + "-name", name, LabelStyle::Heading));
    for (size_t index = 0; index < applications.size(); ++index) {
      const auto &application = applications[index];
      auto box = checkbox(key + "-" + std::to_string(index), application.name,
                          Binding<bool>(application.listed),
                          {lifetime_.token(), [this, application] { save(application); }});
      box.tooltip = application.origin;
      parts.push_back(std::move(box));
    }
    sections.push_back(column(key, std::move(parts)));
  }
  return sections;
}
} // namespace desktop::settings
