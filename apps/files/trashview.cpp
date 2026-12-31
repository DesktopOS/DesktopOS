/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What is in the Trash, in Files
 *   Desktop Files
 **********************************************************/
#include "trashview.h"

#include <algorithm>
#include <iterator>
#include <ui/files/browser.h>
#include <utility>

namespace desktop::files {
namespace {
constexpr const char *kName = "name", *kFrom = "from", *kSize = "size", *kDeleted = "deleted";
} // namespace

void TrashView::hold(Items items) {
  std::set<std::string> held;
  for (const auto &item : selected()) {
    held.insert(item.held);
  }
  auto row = current_.get();
  auto current = row && *row < items_.size() ? items_[*row].held : std::string();

  std::set<std::string_view> kept;
  for (const auto &item : items) {
    kept.insert(item.held);
  }
  auto stays = [&](size_t index) { return kept.contains(items_[index].held); };
  if (auto rows = selection_.get();
      !held.empty() &&
      std::ranges::none_of(held, [&](const auto &one) { return kept.contains(one); })) {
    auto next = ui::files::beside(*rows.begin(), *rows.rbegin(), items_.size(), stays);
    held = next ? std::set{items_[*next].held} : std::set<std::string>();
  }

  ++held_;
  items_ = std::move(items);
  std::map<std::string, uint64_t> sizes;
  for (auto &item : items_) {
    if (auto size = sizes_.find(item.held); item.folder && size != sizes_.end()) {
      item.size = size->second;
      sizes.insert(*size);
    }
  }
  sizes_ = std::move(sizes);
  arrange();
  select(held, current);
}

void TrashView::measured(const std::map<std::string, uint64_t> &sizes) {
  for (auto &item : items_) {
    if (auto size = sizes.find(item.held); item.folder && size != sizes.end()) {
      item.size = size->second;
      sizes_.insert(*size);
    }
  }
}

TrashView::Items TrashView::unmeasured() const {
  Items folders;
  std::ranges::copy_if(items_, std::back_inserter(folders), [this](const auto &item) {
    return item.folder && !sizes_.contains(item.held);
  });
  return folders;
}

TrashView::Items TrashView::selected() const {
  Items chosen;
  for (auto index : selection_.get()) {
    if (index < items_.size()) {
      chosen.push_back(items_[index]);
    }
  }
  return chosen;
}

void TrashView::conventions(locale::Locale locale) {
  locale_ = std::move(locale);
  hold(items_);
}

// Sorts by the column chosen, and items it cannot tell apart by name and then by where they are.
void TrashView::arrange() {
  auto by = sort_.get();
  auto text = [this](const std::string &a, const std::string &b) {
    return locale_.compare(a, b, true);
  };
  auto number = [](uint64_t a, uint64_t b) { return a < b ? -1 : a > b ? 1 : 0; };
  std::ranges::sort(items_, [&](const auto &a, const auto &b) {
    int order = by.column == kDeleted ? number(a.deleted, b.deleted)
                : by.column == kSize  ? number(a.size, b.size)
                : by.column == kFrom  ? text(ui::files::parent(a.from), ui::files::parent(b.from))
                                      : 0;
    order = by.descending ? -order : order;
    if (!order) {
      order = text(ui::files::leaf(a.from), ui::files::leaf(b.from));
      order = by.descending && by.column == kName ? -order : order;
    }
    return order ? order < 0 : a.held < b.held;
  });
}

void TrashView::select(const std::set<std::string> &held, const std::string &current) {
  std::set<size_t> rows;
  std::optional<size_t> row;
  for (size_t index = 0; index < items_.size(); ++index) {
    if (held.contains(items_[index].held)) {
      rows.insert(index);
      row = !row || items_[index].held == current ? std::optional(index) : row;
    }
  }
  selection_.set(std::move(rows));
  current_.set(row);
}

std::string TrashView::status() const {
  auto count = items_.size();
  auto result = std::to_string(count) + (count == 1 ? " item" : " items");
  if (count && unmeasured().empty()) {
    uint64_t bytes = 0;
    for (const auto &item : items_) {
      bytes += item.size;
    }
    result += ", " + ui::files::formatSize(bytes, locale_);
  }
  if (auto chosen = selection_.get().size(); chosen > 1) {
    result += ", " + std::to_string(chosen) + " selected";
  }
  return result;
}

void TrashView::tell(const std::function<void(const Items &)> &what) const {
  if (auto chosen = selected(); what && !chosen.empty()) {
    what(chosen);
  }
}

ui::Element TrashView::toolbar(std::string key, const ui::Lifetime &owner) {
  auto back = ui::icon("back", ui::Icon::Back, "Back", {owner.token(), [this] {
                                                          if (options_.back) {
                                                            options_.back();
                                                          }
                                                        }});
  back.tooltip = "Back";
  auto title = ui::label("title", "Trash");
  title.width = ui::fill();
  bool any = !selection_.get().empty();
  auto putBack =
      ui::button("put-back", "Put Back", {owner.token(), [this] { tell(options_.putBack); }});
  putBack.enabled = any;
  auto erase =
      ui::button("erase", "Delete\u2026", {owner.token(), [this] { tell(options_.erase); }});
  erase.enabled = any;
  auto empty = ui::button("empty", "Empty Trash\u2026", {owner.token(), [this] {
                                                           if (options_.erase && !items_.empty()) {
                                                             options_.erase(items_);
                                                           }
                                                         }});
  empty.enabled = !items_.empty();
  return ui::row(std::move(key), {std::move(back), std::move(title), std::move(putBack),
                                  std::move(erase), std::move(empty)});
}

ui::Element TrashView::table(const ui::Lifetime &owner) {
  ui::Table table;
  table.columns = {{kName, "Name", ui::fill().atLeast(120)},
                   {kFrom, "Original Location", ui::fill().atLeast(120)},
                   {kSize, "Size", ui::fixed(80), true, true},
                   {kDeleted, "Deleted", ui::fixed(150), false, true}};
  table.count = items_.size();
  table.row = [this](size_t index) {
    ui::TableRow row;
    if (index >= items_.size()) {
      return row;
    }
    const auto &item = items_[index];
    bool sized = !item.folder || sizes_.contains(item.held);
    row.icon = item.folder ? ui::Icon::Folder : ui::Icon::File;
    row.cells = {ui::files::leaf(item.from), ui::files::parent(item.from),
                 sized ? ui::files::formatSize(item.size, locale_) : std::string(),
                 ui::files::formatTime(item.deleted, locale_)};
    row.identity = item.held;
    return row;
  };
  table.selected = current_.bind();
  table.selection = selection_.bind();
  table.sort = sort_.bind();
  table.widths = widths_.bind();
  table.contents = kTable;
  table.deleted = held_;
  table.sorted = {owner.token(), [this] { hold(items_); }};
  table.menu = [this, &owner](std::optional<size_t> row) {
    std::vector<ui::Element> items;
    if (row) {
      items.push_back(ui::menuItem("put-back", "Put Back",
                                   {owner.token(), [this] { tell(options_.putBack); }}));
      items.push_back(ui::menuItem("erase", "Delete Permanently\u2026",
                                   {owner.token(), [this] { tell(options_.erase); }}));
    }
    return items;
  };
  auto result = ui::table(std::string(kTable), std::move(table));
  result.label = "Trash";
  result.height = ui::fill();
  return result;
}
} // namespace desktop::files
