/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The sidebar of favorites and volumes in Files
 *   Desktop Files
 **********************************************************/
#include "sidebar.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace desktop::files {
namespace {
// Whether two paths name the same folder, comparing names as volumes do.
bool same(std::string_view a, std::string_view b) {
  return ui::files::within(a, b) && ui::files::within(b, a);
}

std::string nameOf(std::string_view path) {
  auto name = ui::files::leaf(path);
  return name.empty() ? std::string(path) : name;
}

// The paths what a drag carries names, as a favorite or as files.
std::vector<std::string> carried(const std::vector<window::ClipboardItem> &items,
                                 std::string_view format) {
  for (const auto &item : items) {
    if (item.format != format) {
      continue;
    }
    if (format == Sidebar::kFavorite) {
      return {item.data};
    }
    auto files = ui::files::parseClipboard(item.data);
    return files ? files->paths : std::vector<std::string>{};
  }
  return {};
}
} // namespace

void Sidebar::favorites(const std::vector<std::string> &paths) {
  auto before = std::exchange(favorites_, {});
  favorites_ = with(paths, 0);
  if (favorites_ != before) {
    shown_.clear();
  }
}

void Sidebar::volumes(std::vector<Volume> volumes, const locale::Locale &locale) {
  std::ranges::sort(volumes, [&](const Volume &a, const Volume &b) {
    auto order = locale.compare(nameOf(a.path), nameOf(b.path), true);
    return order ? order < 0 : a.path < b.path;
  });
  if (volumes != volumes_) {
    volumes_ = std::move(volumes);
    shown_.clear();
  }
}

bool Sidebar::holds(std::string_view path) const {
  return std::ranges::any_of(favorites_,
                             [&](const std::string &favorite) { return same(favorite, path); });
}

std::vector<std::string> Sidebar::with(const std::vector<std::string> &paths, size_t at) const {
  auto result = favorites_;
  at = std::min(at, result.size());
  std::vector<std::string> added;
  for (const auto &path : paths) {
    if (!path.starts_with('/')) {
      continue;
    }
    auto folder = ui::files::normalize(path);
    if (std::ranges::any_of(added, [&](const auto &other) { return same(other, folder); })) {
      continue;
    }
    auto held =
        std::ranges::find_if(result, [&](const auto &other) { return same(other, folder); });
    if (held != result.end()) {
      if (held - result.begin() < static_cast<std::ptrdiff_t>(at)) {
        --at;
      }
      result.erase(held);
    }
    added.push_back(std::move(folder));
  }
  result.insert(result.begin() + static_cast<std::ptrdiff_t>(at),
                std::make_move_iterator(added.begin()), std::make_move_iterator(added.end()));
  return result;
}

void Sidebar::add(const std::vector<std::string> &paths, size_t at) { change(with(paths, at)); }

void Sidebar::remove(const std::vector<std::string> &paths) {
  auto left = favorites_;
  std::erase_if(left, [&](const std::string &favorite) {
    return std::ranges::any_of(paths, [&](const auto &path) { return same(favorite, path); });
  });
  change(std::move(left));
}

void Sidebar::change(std::vector<std::string> favorites) {
  if (favorites == favorites_) {
    return;
  }
  favorites_ = std::move(favorites);
  shown_.clear();
  if (options_.changed) {
    options_.changed();
  }
}

void Sidebar::width(float width) { width_.set(std::clamp(std::round(width), kNarrowest, kWidest)); }

// The rows: Favorites, each of them, Volumes and each of those, where there are any, and the Trash.
size_t Sidebar::count() const {
  return 1 + favorites_.size() + (volumes_.empty() ? 0 : 1 + volumes_.size()) + 1;
}
Sidebar::Place Sidebar::place(size_t row) const {
  if (row + 1 == count()) {
    return {Place::Kind::Trash};
  }
  auto volumes = 1 + favorites_.size();
  if (row == 0 || row == volumes) {
    return {};
  }
  return row < volumes ? Place{Place::Kind::Favorite, row - 1}
                       : Place{Place::Kind::Volume, row - volumes - 1};
}

std::string Sidebar::pathOf(size_t row) const {
  if (row >= count()) {
    return {};
  }
  auto at = place(row);
  return at.kind == Place::Kind::Favorite ? favorites_[at.index]
         : at.kind == Place::Kind::Volume ? volumes_[at.index].path
         : at.kind == Place::Kind::Trash  ? std::string(kTrash)
                                          : std::string();
}

std::optional<size_t> Sidebar::rowOf(std::string_view path) const {
  if (path == kTrash) {
    return count() - 1;
  }
  for (size_t row = 0; row < count(); ++row) {
    if (place(row).kind != Place::Kind::Heading && same(pathOf(row), path)) {
      return row;
    }
  }
  return std::nullopt;
}

ui::Icon Sidebar::iconOf(std::string_view path) const {
  auto volume =
      std::ranges::find_if(volumes_, [&](const auto &one) { return same(one.path, path); });
  return volume == volumes_.end() ? ui::Icon::Folder
         : volume->share          ? ui::Icon::Share
                                  : ui::Icon::Disk;
}

ui::TableRow Sidebar::row(size_t index) const {
  if (index >= count()) {
    return {};
  }
  auto at = place(index);
  if (at.kind == Place::Kind::Heading) {
    auto title = index == 0 ? "Favorites" : "Volumes";
    return {.cells = {title}, .identity = title, .heading = true};
  }
  if (at.kind == Place::Kind::Trash) {
    return {.icon = ui::Icon::Trash, .cells = {"Trash"}, .identity = std::string(kTrash)};
  }
  // A folder can be both a favorite and a volume. Each is beneath its heading, as a window read as
  // text indents it.
  auto path = pathOf(index);
  auto kind = at.kind == Place::Kind::Favorite ? "favorite " : "volume ";
  return {.icon = iconOf(path), .cells = {nameOf(path)}, .depth = 1, .identity = kind + path};
}

std::vector<ui::Element> Sidebar::menu(std::optional<size_t> row, const ui::Lifetime &owner) {
  if (!row || *row >= count() || place(*row).kind == Place::Kind::Heading) {
    return {};
  }
  auto at = place(*row);
  auto path = pathOf(*row);
  std::vector<ui::Element> items;
  items.push_back(ui::menuItem("open", "Open", {owner.token(), [this, path] {
                                                  if (options_.opened) {
                                                    options_.opened(path);
                                                  }
                                                }}));
  if (at.kind == Place::Kind::Trash) {
    return items;
  }
  if (options_.aside) {
    items.push_back(ui::menuItem("open-tab", "Open in New Tab",
                                 {owner.token(), [this, path] { options_.aside(path); }}));
  }
  items.push_back(ui::separator("opening"));
  if (holds(path)) {
    items.push_back(ui::menuItem("remove-favorite", "Remove from Favorites",
                                 {owner.token(), [this, path] { remove({path}); }}));
  } else {
    items.push_back(ui::menuItem("add-favorite", "Add to Favorites",
                                 {owner.token(), [this, path] { add({path}); }}));
  }
  if (at.kind == Place::Kind::Volume && options_.volumeMenu) {
    auto more = options_.volumeMenu(volumes_[at.index]);
    if (!more.empty()) {
      items.push_back(ui::separator("volume"));
      std::ranges::move(more, std::back_inserter(items));
    }
  }
  return items;
}

std::optional<ui::DragOut> Sidebar::drag(size_t row) const {
  if (row >= count() || place(row).kind != Place::Kind::Favorite) {
    return std::nullopt;
  }
  auto path = pathOf(row);
  return ui::DragOut{.items = {{std::string(kFavorite), path}},
                     .actions = window::kDragMove,
                     .icon = iconOf(path),
                     .label = nameOf(path)};
}

size_t Sidebar::landing(size_t gap) const {
  return std::min(gap > 0 ? gap - 1 : 0, favorites_.size());
}

std::string Sidebar::folderAt(std::optional<size_t> row) const {
  if (!row || *row >= count()) {
    return {};
  }
  auto kind = place(*row).kind;
  return kind == Place::Kind::Favorite || kind == Place::Kind::Volume ? pathOf(*row)
                                                                      : std::string();
}

// A favorite moves among the favorites. Files go into the favorite, volume or Trash they are held
// over, by a move where the drag offers one and else a copy. Between two favorites, and where they
// go into nothing, they are added to the favorites, after the last from below them: linked to, or
// copied where the drag offers no link, either of which leaves them where they are.
ui::TableDrop Sidebar::dropping(const ui::TableSpot &at, const ui::DragOffer &offer) const {
  if (at.row && *at.row < count() && place(*at.row).kind == Place::Kind::Trash) {
    bool files = offer.holds(ui::files::kClipboardFiles) && offer.actions & window::kDragMove;
    return files ? ui::TableDrop{.action = window::kDragMove, .row = at.row} : ui::TableDrop{};
  }
  const bool favorite = offer.holds(kFavorite);
  if (!favorite && !offer.holds(ui::files::kClipboardFiles)) {
    return {};
  }

  // A drag from this window shows what it carries, so a drop that would change nothing is refused.
  auto paths = offer.own ? carried(*offer.own, favorite ? kFavorite : ui::files::kClipboardFiles)
                         : std::vector<std::string>{};
  auto among = [&, to = landing(at.gap)](uint8_t action, const std::vector<std::string> &added) {
    bool changes = action != window::kDragNone && (!offer.own || with(added, to) != favorites_);
    return changes ? ui::TableDrop{.action = action, .gap = to + 1} : ui::TableDrop{};
  };
  if (favorite) {
    return among(offer.actions & window::kDragMove, paths);
  }

  const bool move = offer.actions & window::kDragMove, copy = offer.actions & window::kDragCopy;
  const bool link = offer.actions & window::kDragLink;
  auto folders = paths;
  if (options_.folder) {
    std::erase_if(folders, [&](const std::string &path) { return !options_.folder(path); });
  }
  auto folder = folderAt(at.row);
  if (folder.empty()) {
    return among(link ? window::kDragLink : offer.actions & window::kDragCopy, folders);
  }
  // Over a place only a link adds to the favorites, which tells it from a copy into the folder when
  // it is dropped.
  auto added = among(offer.actions & window::kDragLink, folders);
  bool files = (move || copy) && (!offer.own || !ui::files::landed(paths, folder, move).empty());
  bool edge = at.between && place(*at.row).kind == Place::Kind::Favorite;
  if (!files || (edge && added.action != window::kDragNone)) {
    return added;
  }
  return {.action = move ? window::kDragMove : window::kDragCopy, .row = at.row};
}

void Sidebar::drop(const ui::TableSpot &at, uint8_t action,
                   std::vector<window::ClipboardItem> items) {
  if (at.row && *at.row < count() && place(*at.row).kind == Place::Kind::Trash) {
    if (auto files = carried(items, ui::files::kClipboardFiles);
        !files.empty() && options_.trashed) {
      options_.trashed(std::move(files));
    }
    return;
  }
  auto to = landing(at.gap);
  if (auto favorite = carried(items, kFavorite); !favorite.empty()) {
    add(favorite, to);
    return;
  }
  auto files = carried(items, ui::files::kClipboardFiles);
  if (auto folder = folderAt(at.row); !folder.empty() && action != window::kDragLink) {
    bool move = action == window::kDragMove;
    files = ui::files::landed(files, folder, move);
    if (!files.empty() && options_.filed) {
      options_.filed({move, std::move(files)}, std::move(folder));
    }
  } else if (!files.empty() && options_.dropped) {
    options_.dropped(std::move(files), to);
  }
}

std::vector<ui::Element> Sidebar::view(const std::string &folder, bool focused, float room,
                                       const ui::Lifetime &owner) {
  if (!focused || folder != shown_) {
    selected_.set(rowOf(folder));
    shown_ = folder;
  }
  ui::Table table;
  table.columns = {{"name", {}, ui::fill()}};
  table.count = count();
  table.row = [this](size_t index) { return row(index); };
  table.selected = selected_.bind();
  table.header = false;
  table.openOnPress = true;
  table.menu = [this, &owner](std::optional<size_t> row) { return menu(row, owner); };
  table.aside = [this](size_t row) {
    if (auto folder = folderAt(row); !folder.empty() && options_.aside) {
      options_.aside(folder);
    }
  };
  table.drag = [this](size_t row) { return drag(row); };
  table.dropping = [this](const ui::TableSpot &at, const ui::DragOffer &offer) {
    return dropping(at, offer);
  };
  table.dropped = [this](const ui::TableSpot &at, uint8_t action,
                         std::vector<window::ClipboardItem> items) {
    drop(at, action, std::move(items));
  };
  auto list = ui::table("places", std::move(table), {owner.token(), [this] {
                                                       auto chosen = selected_.get();
                                                       auto path = chosen ? pathOf(*chosen) : "";
                                                       if (!path.empty() && options_.opened) {
                                                         options_.opened(path);
                                                       }
                                                     }});
  list.label = "Places";
  auto most = std::clamp(std::floor(room - ui::kSplitterWidth - kLeastBeside), kNarrowest, kWidest);
  list.width = std::min(width_.get(), most);
  list.height = ui::fill();
  auto splitter = ui::splitter("split", "Sidebar width", width_.bind(),
                               {.least = kNarrowest, .most = most}, {owner.token(), [this] {
                                                                       if (options_.resized) {
                                                                         options_.resized();
                                                                       }
                                                                     }});
  std::vector<ui::Element> result;
  result.push_back(std::move(list));
  result.push_back(std::move(splitter));
  return result;
}
} // namespace desktop::files
