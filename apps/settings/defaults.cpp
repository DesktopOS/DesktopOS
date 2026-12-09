/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Settings window's Default Apps page
 *   Desktop Settings
 **********************************************************/
#include "defaults.h"
#include <settings/pages.h>

#include <algorithm>
#include <cctype>
#include <functional>
#include <ui/host.h>

namespace desktop::settings {
namespace {

// How wide a section of the page grows, as the other pages' do, how tall a table's row is before
// the text grows, and how much its frame adds. A table's header and rows grow with the text.
constexpr float kWidest = 640;
constexpr float kRow = 18;
constexpr float kFrame = 4;
// The caption before each table's drop-down, at least, so they line up while their text fits.
constexpr float kCaptionWidth = 80;
// What a type opens with when the types beneath it open with different applications.
constexpr const char *kSeveral = "Several";

// A type's extensions as a person types them, such as ".jpg, .jpeg".
std::string extensionsOf(const applications::Type &type) {
  std::string text;
  for (const auto &extension : type.extensions) {
    if (!text.empty()) {
      text += ", ";
    }
    text += "." + extension;
  }
  return text;
}

// `why`, which settings/opening.h words to follow a colon, as a sentence of its own.
std::string sentence(std::string why) {
  if (!why.empty()) {
    why[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(why[0])));
  }
  return why + ".";
}

// The type `type` is listed beneath: the first it conforms to, but data, which every type does.
std::string parentOf(const applications::Type &type) {
  for (const auto &broader : type.conforms) {
    if (broader != applications::kDataType) {
      return broader;
    }
  }
  return {};
}
} // namespace

Form::Page DefaultsPage::page() {
  return {.name = std::string(pages::kDefaults.name),
          .heading = std::string(pages::kDefaults.heading),
          .replaces = std::string(pages::kDefaults.replaces),
          .view = [this] { return view(); },
          .shown = [this] { load(); },
          .status = [this] { return status_; }};
}

void DefaultsPage::load() {
  status_.clear();
  catalog_.read();
  registry_ = {};
  std::string error;
  hasRegistry_ = registry_.read(applications::kTypesPath, error);
  if (!hasRegistry_) {
    status_ = "The types of file could not be read: " + error + ".";
  }
  opening::Choices choices;
  if (!opening::read(choices, error)) {
    status_ = sentence(error);
  }
  types_ = std::move(choices.types);
  schemes_ = std::move(choices.schemes);
  const auto &handlers = catalog_.handlers();

  // Each type an application opens, and the types it is beneath, in the registry's order.
  listed_.clear();
  if (hasRegistry_) {
    std::set<std::string, std::less<>> opened, wanted;
    for (const auto &type : registry_.types()) {
      if ((type.name == applications::kDataType) ||
          std::ranges::none_of(handlers, [&](const applications::Handler &handler) {
            return applications::opens(handler, registry_, type.name);
          })) {
        continue;
      }
      opened.insert(type.name);
      for (auto name = type.name; !name.empty() && wanted.insert(name).second;) {
        const auto *found = registry_.find(name);
        name = found ? parentOf(*found) : std::string();
      }
    }
    for (const auto &type : registry_.types()) {
      if (wanted.contains(type.name)) {
        listed_.push_back({type.name, parentOf(type), opened.contains(type.name)});
      }
    }
  }
  arrange();

  // Every scheme an application opens, by name.
  links_.rows.clear();
  for (const auto &handler : handlers) {
    for (const auto &scheme : handler.schemes) {
      if (!std::ranges::contains(links_.rows, scheme)) {
        links_.rows.push_back(scheme);
      }
    }
  }
  std::ranges::sort(links_.rows);
  for (auto *table : {&files_, &links_}) {
    auto found = std::ranges::find(table->rows, table->chosen);
    table->selected.set(found != table->rows.end()
                            ? std::optional<size_t>(found - table->rows.begin())
                        : table->rows.empty() ? std::nullopt
                                              : std::optional<size_t>(0));
    selected(*table);
  }
  if (host_) {
    host_->invalidate();
  }
}

void DefaultsPage::arrange() {
  rows_.clear();
  std::function<void(const std::string &, unsigned)> add = [&](const std::string &parent,
                                                               unsigned depth) {
    for (const auto &each : listed_) {
      if (each.parent != parent) {
        continue;
      }
      auto children = std::ranges::contains(listed_, each.type, &Listed::parent);
      rows_.push_back({each.type, depth, children});
      if (children && open_.contains(each.type)) {
        add(each.type, depth + 1);
      }
    }
  };
  add({}, 0);
  files_.rows.clear();
  for (const auto &row : rows_) {
    files_.rows.push_back(row.type);
  }
  auto found = std::ranges::find(files_.rows, files_.chosen);
  if (found != files_.rows.end()) {
    files_.selected.set(found - files_.rows.begin());
  }
}

std::vector<std::string> DefaultsPage::beneath(const std::string &type) const {
  std::vector<std::string> found;
  std::function<void(const std::string &)> walk = [&](const std::string &parent) {
    for (const auto &each : listed_) {
      if (each.parent == parent) {
        found.push_back(each.type);
        walk(each.type);
      }
    }
  };
  walk(type);
  return found;
}

std::vector<const applications::Handler *> DefaultsPage::candidates(const Table &table,
                                                                    const std::string &row) const {
  std::vector<const applications::Handler *> found;
  auto add = [&](const std::vector<applications::Ranked> &ranked) {
    for (const auto &each : ranked) {
      if (!std::ranges::contains(found, each.handler)) {
        found.push_back(each.handler);
      }
    }
  };
  if (&table == &links_) {
    add(applications::rankScheme(catalog_.handlers(), schemes_, row));
    return found;
  }
  if (!hasRegistry_) {
    return found;
  }
  auto listed = std::ranges::find(listed_, row, &Listed::type);
  if ((listed != listed_.end()) && !listed->opened) {
    for (const auto &type : beneath(row)) {
      add(applications::rank(catalog_.handlers(), registry_, types_, {type}));
    }
  } else {
    add(applications::rank(catalog_.handlers(), registry_, types_, {row}));
  }
  return found;
}

std::string DefaultsPage::opener(const Table &table, const std::string &row) const {
  auto listed = std::ranges::find(listed_, row, &Listed::type);
  if ((&table == &files_) && (listed != listed_.end()) && !listed->opened) {
    std::string common;
    for (const auto &type : beneath(row)) {
      auto each = std::ranges::find(listed_, type, &Listed::type);
      if (!each->opened) {
        continue;
      }
      auto name = opener(table, type);
      if (!common.empty() && (name != common)) {
        return kSeveral;
      }
      common = name;
    }
    return common;
  }
  auto found = candidates(table, row);
  return found.empty() ? std::string() : found.front()->name;
}

bool DefaultsPage::chosen(const Table &table, const std::string &row) const {
  const auto &made = (&table == &files_) ? types_ : schemes_;
  if (applications::chosenFor(made, row)) {
    return true;
  }
  return (&table == &files_) && std::ranges::any_of(beneath(row), [&](const std::string &type) {
           return applications::chosenFor(made, type) != nullptr;
         });
}

void DefaultsPage::selected(Table &table) {
  auto index = table.selected.get();
  if (!index || (*index >= table.rows.size())) {
    table.chosen.clear();
    table.application.set({});
    return;
  }
  table.chosen = table.rows[*index];
  table.application.set(opener(table, table.chosen));
}

void DefaultsPage::choose(Table &table, std::optional<std::string> name) {
  if (table.chosen.empty()) {
    return;
  }
  auto row = table.chosen;
  auto files = &table == &files_;
  std::vector<std::pair<std::string, std::string>> made;
  std::vector<std::string> forgotten;
  if (name) {
    auto offered = candidates(table, row);
    auto handler = std::ranges::find_if(
        offered, [&](const applications::Handler *each) { return each->name == *name; });
    if (handler == offered.end()) {
      return;
    }
    const auto *application = *handler;
    if (!files) {
      made.emplace_back(row, application->application());
    } else {
      // The row, if it opens it, and each type beneath it that it opens and would not otherwise
      // open with it.
      auto after = types_;
      auto set = [&](const std::string &type) {
        std::erase_if(after, [&](const auto &each) { return each.first == type; });
        after.emplace_back(type, application->application());
        made.emplace_back(type, application->application());
      };
      if (applications::opens(*application, registry_, row)) {
        set(row);
      }
      for (const auto &type : beneath(row)) {
        if (!applications::opens(*application, registry_, type)) {
          continue;
        }
        auto ranked = applications::rank(catalog_.handlers(), registry_, after, {type});
        if (!ranked.empty() && (ranked.front().handler != application)) {
          set(type);
        }
      }
    }
  } else {
    const auto &before = files ? types_ : schemes_;
    auto keys = files ? beneath(row) : std::vector<std::string>();
    keys.insert(keys.begin(), row);
    for (const auto &key : keys) {
      if (applications::chosenFor(before, key)) {
        forgotten.push_back(key);
      }
    }
  }
  std::string error;
  auto saved = opening::change(table.map, made, forgotten, error);
  load();
  if (!saved) {
    status_ = "Could not save the choice: " + error;
  } else {
    status_ = describe(table, row) + " opens with " + table.application.get() + ".";
  }
}

std::string DefaultsPage::describe(const Table &table, const std::string &row) const {
  if (&table == &files_) {
    if (const auto *type = registry_.find(row)) {
      return type->description;
    }
  }
  return row;
}

std::vector<ui::Element> DefaultsPage::view() {
  std::vector<ui::Element> sections{typesView(), schemesView()};
  for (auto &section : sections) {
    section.width = ui::fill().atMost(kWidest);
  }
  return sections;
}

ui::Element DefaultsPage::typesView() {
  using namespace ui;
  ui::Table table;
  table.columns = {{"type", "Type", fill(3)},
                   {"extensions", "Extensions", fill(2)},
                   {"application", "Opens with", fill(2)}};
  table.count = rows_.size();
  table.row = [this](size_t index) {
    if (index >= rows_.size()) {
      return TableRow{};
    }
    const auto &row = rows_[index];
    const auto *type = registry_.find(row.type);
    TableRow made;
    made.icon = row.type == applications::kFolderType ? Icon::Folder : Icon::File;
    made.cells = {describe(files_, row.type), type ? extensionsOf(*type) : std::string(),
                  opener(files_, row.type)};
    made.depth = row.depth;
    made.disclosure = !row.beneath               ? Disclosure::None
                      : open_.contains(row.type) ? Disclosure::Open
                                                 : Disclosure::Closed;
    made.identity = row.type;
    return made;
  };
  table.selected = files_.selected.bind();
  table.selectionChanged = {lifetime_.token(), [this] { selected(files_); }};
  table.keepSelection = true;
  table.outline = true;
  // Showing or hiding a type's narrower types keeps the same type selected.
  table.disclose = [this](size_t index, bool open) {
    if (index >= rows_.size()) {
      return;
    }
    if (open) {
      open_.insert(rows_[index].type);
    } else {
      open_.erase(rows_[index].type);
    }
    arrange();
    if (host_) {
      host_->invalidate();
    }
  };
  auto shown = ui::table("defaults-types", std::move(table));
  shown.label = "Types of file";
  shown.height = textHeight(kRow * 11 + kFrame, 11);
  return column("defaults-files", {label("defaults-files-heading", "Files", LabelStyle::Heading),
                                   std::move(shown), chooser(files_, "defaults-types")});
}

ui::Element DefaultsPage::schemesView() {
  using namespace ui;
  ui::Table table;
  table.columns = {{"scheme", "Scheme", fill(1)}, {"application", "Opens with", fill(1)}};
  table.count = links_.rows.size();
  table.row = [this](size_t index) {
    if (index >= links_.rows.size()) {
      return TableRow{};
    }
    const auto &scheme = links_.rows[index];
    TableRow made;
    made.cells = {scheme + ":", opener(links_, scheme)};
    made.identity = scheme;
    return made;
  };
  table.selected = links_.selected.bind();
  table.selectionChanged = {lifetime_.token(), [this] { selected(links_); }};
  table.keepSelection = true;
  auto shown = ui::table("defaults-schemes", std::move(table));
  shown.label = "Links";
  auto rows = std::clamp<size_t>(links_.rows.size(), 2, 6);
  shown.height =
      textHeight(kRow * static_cast<float>(1 + rows) + kFrame, static_cast<float>(1 + rows));
  return column("defaults-links", {label("defaults-links-heading", "Links", LabelStyle::Heading),
                                   std::move(shown), chooser(links_, "defaults-schemes")});
}

ui::Element DefaultsPage::chooser(Table &table, const std::string &key) {
  using namespace ui;
  std::vector<std::string> names;
  for (const auto *each : candidates(table, table.chosen)) {
    names.push_back(each->name);
  }
  auto enabled = names.size() > 1;
  // What it opens with now, such as "Several", even where that is none of them.
  if (std::ranges::find(names, table.application.get()) == names.end()) {
    names.push_back(table.application.get());
  }
  auto caption = label(key + "-caption", "Open with");
  caption.width = content().atLeast(kCaptionWidth);
  auto choice =
      comboBox(key + "-application", std::move(names), table.application.bind(),
               {lifetime_.token(), [this, &table] { choose(table, table.application.get()); }});
  choice.enabled = enabled;
  auto reset = button(key + "-default", "Use Default",
                      {lifetime_.token(), [this, &table] { choose(table, std::nullopt); }},
                      chosen(table, table.chosen));
  reset.tooltip = "Forgets your choice, so the system chooses.";
  return row(key + "-choosing", {std::move(caption), std::move(choice), std::move(reset)});
}
} // namespace desktop::settings
