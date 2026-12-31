/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What is in the Trash, in Files
 *   Desktop Files
 **********************************************************/
#pragma once
#include <functional>
#include <locale/locale.h>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <ui/files/trashed.h>
#include <vector>

// The Trash as Files shows it in place of a folder: everything in the Trash of every volume, with
// where each item was, its size and when it was deleted, and buttons to put items back, delete them
// for good and empty it. It reads and changes nothing itself, so the build machine's tests run it.
// See apps/files/README.md#the-trash.
namespace desktop::files {

class TrashView {
public:
  using Items = std::vector<ui::files::Trashed>;

  // The key of its table, which has the keyboard while it is shown.
  static constexpr std::string_view kTable = "trashed";

  struct Options {
    // Put these back, or ask whether to delete them for good.
    std::function<void(const Items &)> putBack, erase;
    // Go back to the folder shown before.
    std::function<void()> back;
  };

  explicit TrashView(Options options) : options_(std::move(options)) {}
  TrashView(const TrashView &) = delete;
  TrashView &operator=(const TrashView &) = delete;

  // Whether it is shown, which its owner decides.
  bool shown() const { return shown_; }
  void show(bool shown) { shown_ = shown; }

  // What is in the Trash. Items selected stay selected, or once they have all gone, the one in the
  // row after them is, or else before them. Folders measured keep their sizes.
  void hold(Items items);
  // The sizes of folders by where they are held, which are blank until they are given; and the
  // folders without one.
  void measured(const std::map<std::string, uint64_t> &sizes);
  Items unmeasured() const;

  const Items &items() const { return items_; }
  Items selected() const;
  void conventions(locale::Locale locale);

  // How many items there are and how much they hold, once every folder has been measured.
  std::string status() const;

  // The buttons, and the table. `owner` guards the actions declared.
  ui::Element toolbar(std::string key, const ui::Lifetime &owner);
  ui::Element table(const ui::Lifetime &owner);

private:
  void arrange();
  void select(const std::set<std::string> &held, const std::string &current);
  void tell(const std::function<void(const Items &)> &what) const;

  Options options_;
  bool shown_ = false;
  locale::Locale locale_;
  Items items_;
  uint64_t held_ = 0;                     // how many times it has been given them
  std::map<std::string, uint64_t> sizes_; // of folders, by where they are held
  ui::State<std::optional<size_t>> current_{std::nullopt};
  ui::State<std::set<size_t>> selection_{std::set<size_t>()};
  ui::State<ui::TableSort> sort_{ui::TableSort{"deleted", true}};
  ui::State<ui::TableWidths> widths_{ui::TableWidths()};
};
} // namespace desktop::files
