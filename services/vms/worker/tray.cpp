/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The tray icons of Linux's programs on the host's bar
 *   Desktop VM Manager
 **********************************************************/
#include "tray.h"
#include <algorithm>
#include <bar/publisher.h>
#include <base/channel.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <charconv>
#include <optional>
#include <set>
#include <utility>
#include <window.rpc.h>

namespace desktop::vms::worker {
namespace {
// The most icons at once, which is more than anybody has.
constexpr size_t kMostIcons = 32;

// The rows a menu that is empty until it is opened has room for as it opens.
constexpr uint16_t kFilledRows = 8;
} // namespace

class Tray::Item final : public bar::Actions {
public:
  Item(Tray &tray, uint32_t icon) : icon(icon), publisher(tray.executor_, *this), tray_(tray) {}

  void opened(std::string menu) override {
    see();
    auto row = rowOf(menu);
    if (!gone && row) {
      tray_.listener_.used(icon, Use::kOpened, *row);
    }
  }

  void dismissed() override {
    status = {};
    if (!gone) {
      tray_.listener_.answered(icon, Answer::kDismissed, {});
    }
  }

  base::Async<bar::Form> activate(std::string entry) override {
    if (gone) {
      co_return bar::Form{};
    }
    if (std::ranges::contains(status.actions, entry, &window::StatusAction::id)) {
      tray_.listener_.answered(icon, Answer::kPressed, entry);
    } else if (entry.empty()) {
      see();
      tray_.listener_.used(icon, Use::kPressed, 0);
    } else if (auto row = rowOf(entry)) {
      tray_.listener_.used(icon, Use::kChosen, *row);
    }
    co_return bar::Form{};
  }

  // Publishes the icon as it now is.
  void publish() {
    bar::State state;
    state.shown = look.shown;
    state.name = look.title;
    state.icon.side = look.side;
    state.icon.pixels = look.pixels;
    state.tooltip = look.tooltip.empty() ? look.title : look.tooltip;
    state.status = status;
    state.popup = look.opens ? bar::Popup::Menus : bar::Popup::Action;
    if (look.opens) {
      state.menus = menus;
    }
    publisher.publish(std::move(state));
  }

  const uint32_t icon;
  bar::Publisher publisher;
  Look look;
  // Its own menu, then those its rows open.
  std::vector<bar::Menu> menus = {{"0", {}, 0, kFilledRows}};
  window::Status status;
  // Whether it is on its way to the bar, or there; whether the desktop has it; and whether its
  // program has taken it away.
  bool placed = false;
  bool taken = false;
  bool gone = false;

private:
  // The desktop ends a status that only waited to be seen.
  void see() {
    if (window::endsOnceSeen(status.state)) {
      status = {};
      if (!gone) {
        tray_.listener_.answered(icon, Answer::kSeen, {});
      }
    }
  }

  // Menus and entries are named by the rows' numbers.
  static std::optional<int32_t> rowOf(const std::string &name) {
    int32_t row = 0;
    auto end = name.data() + name.size();
    auto [at, error] = std::from_chars(name.data(), end, row);
    return ((error == std::errc()) && (at == end)) ? std::optional(row) : std::nullopt;
  }

  Tray &tray_;
};

Tray::Tray(base::Executor &executor, Host host) : executor_(executor), host_(std::move(host)) {}

Tray::~Tray() = default;

void Tray::listen(Listener listener) {
  clear();
  listener_ = std::move(listener);
}

void Tray::show(uint32_t icon, Look look) {
  auto &item = items_[icon];
  if (!item) {
    if (items_.size() > kMostIcons) {
      items_.erase(icon);
      return;
    }
    item = std::make_shared<Item>(*this, icon);
  }
  item->look = std::move(look);
  item->publish();
  if (item->look.shown && !item->placed) {
    item->placed = true;
    executor_.spawn(put(*this, item));
  }
  count();
}

void Tray::setMenus(uint32_t icon, std::vector<Row> rows) {
  auto found = items_.find(icon);
  if (found == items_.end()) {
    return;
  }
  std::vector<bar::Menu> menus = {{"0", {}, 0, 0}};
  for (const auto &row : rows) {
    if (row.entry.kind == bar::Entry::Kind::Menu) {
      menus.push_back({std::to_string(row.row), {}, 0, 0});
    }
  }
  // Each row once, since the desktop finds what was chosen by its number.
  std::set<int32_t> known = {0};
  for (auto &row : rows) {
    auto menu = std::ranges::find(menus, std::to_string(row.menu), &bar::Menu::identifier);
    if ((menu == menus.end()) || !known.insert(row.row).second) {
      continue;
    }
    row.entry.identifier = std::to_string(row.row);
    if (row.entry.kind == bar::Entry::Kind::Menu) {
      row.entry.menu = row.entry.identifier;
    }
    menu->entries.push_back(std::move(row.entry));
  }
  for (auto &menu : menus) {
    menu.rows = menu.entries.empty() ? kFilledRows : 0;
  }
  found->second->menus = std::move(menus);
  found->second->publish();
}

void Tray::setStatus(uint32_t icon, window::Status status) {
  if (auto found = items_.find(icon); found != items_.end()) {
    found->second->status = std::move(status);
    found->second->publish();
  }
}

void Tray::remove(uint32_t icon) {
  if (auto found = items_.find(icon); found != items_.end()) {
    leave(found->second);
    items_.erase(found);
    count();
  }
}

void Tray::clear() {
  for (auto &[icon, item] : std::exchange(items_, {})) {
    leave(item);
  }
  count();
}

void Tray::leave(const ItemPointer &item) {
  std::erase_if(leaving_, [](const ItemPointer &gone) { return gone->publisher.idle(); });
  item->gone = true;
  item->publisher.disconnect();
  leaving_.push_back(item);
}

// Says how many are on the bar.
void Tray::count() {
  auto shown = static_cast<size_t>(std::ranges::count_if(
      items_, [](const auto &each) { return each.second->taken && each.second->look.shown; }));
  if (shown != std::exchange(counted_, shown)) {
    host_.showing(shown);
  }
}

// Puts an icon on the bar, and again when the desktop starts again.
base::Task Tray::put(Tray &tray, ItemPointer item) {
  auto entry = co_await tray.host_.entry(item->look.names);
  auto status = SystemCallError::kNotFound;
  if (auto opened = co_await base::openService(tray.executor_, "windows");
      opened.ok() && !item->gone) {
    base::rpc::Client transport(tray.executor_, opened.handles.service.take(),
                                rpc::Compositor::kInterfaceId);
    transport.start();
    rpc::Compositor::Client compositor(transport);
    auto ends = base::Channel::create();
    item->publisher.connect(std::move(ends.first), [&tray, held = std::weak_ptr<Item>(item)] {
      if (auto item = held.lock(); item && item->taken && !item->gone) {
        tray.executor_.spawn(put(tray, item));
      }
    });
    auto request = compositor.addBarItemRequest();
    request.setEntry(entry.c_str());
    request.handles.item = std::move(ends.second);
    status = (co_await request.send()).status();
    transport.stop();
  }
  if (item->gone) {
    co_return;
  }
  item->taken = status == SystemCallError::kSuccess;
  if (!item->taken) {
    // Routine for a Linux tool that did not declare windows:bar.
    base::logDebug("A tray icon of Linux's is not on the bar (%d).", static_cast<int>(status));
  }
  tray.count();
}
} // namespace desktop::vms::worker
