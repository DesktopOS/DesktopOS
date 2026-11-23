/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's Media Extensions page
 *   Desktop Applications
 **********************************************************/
#include "media.h"
#include <algorithm>
#include <applications/catalog.h>
#include <media/streams.h>
#include <settings/registry.h>
#include <settings/store.h>
#include <ui/host.h>

namespace desktop::settings {
namespace {

// `names` as a person reads them, by what `shown` calls each, joined with commas.
template <typename Shown> std::string listed(const std::vector<std::string> &names, Shown shown) {
  std::string text;
  for (const auto &name : names) {
    if (!text.empty()) {
      text += ", ";
    }
    text += shown(name);
  }
  return text;
}
} // namespace

Form::Page MediaPage::page() {
  return {.name = "media",
          .heading = "Media Extensions",
          .replaces = "system.media",
          .view = [this] { return view(); },
          .shown = [this] { load(); },
          .status = [this] { return status_; }};
}

void MediaPage::load() {
  applications::Catalog catalog;
  catalog.read();
  Diagnostic error;
  auto store = domain::open({}, "system.media", error);
  const auto *disabled = store ? store->get("disabled") : nullptr;
  auto off = [&](const std::string &path) {
    return disabled && disabled->isArray() &&
           std::ranges::any_of(disabled->asArray(), [&](const Value &each) {
             return each.isString() && each.asString() == path;
           });
  };
  extensions_.clear();
  for (const auto &extension : catalog.extensions()) {
    extensions_.push_back({.name = extension.name,
                           .path = extension.path,
                           .reads = extension.reads,
                           .decodes = extension.decodes,
                           .unknown = extension.unknown,
                           .used = std::make_shared<bool>(!off(extension.path))});
  }
  status_ = store ? "" : "The media extensions' settings could not be read: " + error.format();
  if (host_) {
    host_->invalidate();
  }
}

void MediaPage::save() {
  Value::Array disabled;
  for (const auto &extension : extensions_) {
    if (!*extension.used) {
      disabled.push_back(Value(extension.path));
    }
  }
  Diagnostic error;
  auto store = domain::open({}, "system.media", error);
  if (store && store->set("disabled", Value(std::move(disabled)), error) && store->save(error)) {
    status_ = "Saved. A film or recording opened from now on uses what is turned on.";
  } else {
    status_ = "The media extensions' settings could not be saved: " + error.format();
  }
  if (host_) {
    host_->invalidate();
  }
}

std::vector<ui::Element> MediaPage::view() {
  using namespace ui;
  std::vector<Element> sections;
  sections.push_back(paragraph(
      "media-introduction",
      "Programs installed in /User/Apps that play film and sound formats the system cannot play "
      "itself. One is used only for what the system has no reader or decoder of its own for, and "
      "runs apart from everything else, seeing nothing but the file it plays. Turning one off "
      "applies to what is opened from then on."));
  if (extensions_.empty()) {
    sections.push_back(
        label("media-none", "No media extension is installed.", LabelStyle::Secondary));
  }
  for (size_t index = 0; index < extensions_.size(); ++index) {
    const auto &extension = extensions_[index];
    auto key = "media-" + std::to_string(index);
    std::vector<Element> parts;
    parts.push_back(label(key + "-name", extension.name, LabelStyle::Heading));
    parts.push_back(label(key + "-path", extension.path, LabelStyle::Secondary));
    if (!extension.reads.empty()) {
      parts.push_back(
          paragraph(key + "-reads", "Reads " + listed(extension.reads, [](const std::string &type) {
                                      return std::string(media::shownNameOf(type));
                                    })));
    }
    if (!extension.decodes.empty()) {
      parts.push_back(paragraph(key + "-decodes",
                                "Decodes " + listed(extension.decodes, [](const std::string &name) {
                                  return std::string(media::nameOf(media::codecNamed(name)));
                                })));
    }
    if (!extension.unknown.empty()) {
      parts.push_back(
          paragraph(key + "-unknown",
                    "Also names, unknown to the system and never used: " +
                        listed(extension.unknown, [](const std::string &name) { return name; })));
    }
    parts.push_back(checkbox(key + "-used", "Use", Binding<bool>(extension.used),
                             {lifetime_.token(), [this] { save(); }}));
    sections.push_back(column(key, std::move(parts)));
  }
  return sections;
}
} // namespace desktop::settings
