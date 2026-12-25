/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The tray icons of Linux's programs on the host's bar
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <bar/item.h>
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <window/status.h>

namespace desktop::vms::worker {

// Puts each tray icon of Linux's programs on the desktop's bar as an item of the application it is
// of, and says what a person does with it. See services/vms/bridge.md#tray-icons.
//
// Everything runs on the executor it is given, and is called from its thread.
class Tray {
public:
  struct Host {
    // How many icons are on the bar, as that changes.
    std::function<void(size_t icons)> showing;

    // The id of the launch entry an icon is for, by the names its application may have, or nothing
    // where it has none (Applications::entryAmong).
    std::function<base::Async<std::string>(std::vector<std::string> names)> entry;
  };

  // What a person did with an icon: pressed it, opened the menu `row` opens, or its own with 0, or
  // chose the row `row`.
  enum class Use : uint8_t { kPressed, kOpened, kChosen };

  // What a person did about an icon's status: looked, which ended a new one, pressed the button
  // `name`, or dismissed a time-critical one.
  enum class Answer : uint8_t { kSeen, kPressed, kDismissed };

  struct Listener {
    std::function<void(uint32_t icon, Use use, int32_t row)> used;
    std::function<void(uint32_t icon, Answer answer, const std::string &name)> answered;
  };

  // An icon as its program has it: whether it would have it seen, whether it opens a menu, and
  // its picture as bar::Icon has one, or none for its application's.
  struct Look {
    bool shown = false;
    bool opens = false;
    uint32_t side = 0;
    std::vector<uint8_t> pixels;
    std::string title;
    std::string tooltip;
    std::vector<std::string> names;
  };

  // A row of an icon's menus: `menu` is the row that opens the menu it is in, or 0 for the icon's
  // own, and an entry of the kind bar::Entry::Kind::Menu opens one.
  struct Row {
    int32_t menu = 0;
    int32_t row = 0;
    bar::Entry entry;
  };

  // The most rows of an icon's menus together, and bytes in the label of one, which leaves a
  // message room for them.
  static constexpr size_t kMostRows = 256;
  static constexpr size_t kMostLabel = 96;

  Tray(base::Executor &executor, Host host);
  ~Tray();
  Tray(const Tray &) = delete;
  Tray &operator=(const Tray &) = delete;

  // Who hears what a person does from now on. The icons of whoever did before go.
  void listen(Listener listener);

  // An icon, new or as it now is.
  void show(uint32_t icon, Look look);
  void setMenus(uint32_t icon, std::vector<Row> rows);
  void setStatus(uint32_t icon, window::Status status);
  void remove(uint32_t icon);
  void clear();

private:
  class Item;
  using ItemPointer = std::shared_ptr<Item>;

  static base::Task put(Tray &tray, ItemPointer item);
  void count();
  void leave(const ItemPointer &item);

  base::Executor &executor_;
  Host host_;
  Listener listener_;
  std::map<uint32_t, ItemPointer> items_;
  // Those gone, each until the calls the desktop made of it have ended.
  std::vector<ItemPointer> leaving_;
  size_t counted_ = 0;
};
} // namespace desktop::vms::worker
