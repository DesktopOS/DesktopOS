/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The sidebar of favorites and volumes in Files
 *   Desktop Files
 **********************************************************/
#pragma once
#include <functional>
#include <locale/locale.h>
#include <optional>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <ui/files/browser.h>
#include <vector>

// Files' sidebar: the folders a person keeps as favorites, then the volumes under /Volumes, then
// the Trash, to the left of the folder shown. It reads and saves nothing itself, so the build
// machine's tests run it; its owner gives it both lists and saves the favorites as they change. See
// apps/files/README.md#the-sidebar.
namespace desktop::files {

class Sidebar {
public:
  // How wide it is until a person drags its splitter, the least and most they can make it, and the
  // least it leaves the folder beside it, in logical units.
  static constexpr float kWidth = 150;
  static constexpr float kNarrowest = 80, kWidest = 400;
  static constexpr float kLeastBeside = 200;

  // The format a favorite dragged from the sidebar is in: its path. Only a sidebar takes it, so
  // dragging one never moves the folder.
  static constexpr std::string_view kFavorite = "application/x-desktop-favorite";

  // What the Trash is opened as and shown as, in place of a folder's path.
  static constexpr std::string_view kTrash = "trash:";

  struct Volume {
    std::string path;
    bool share = false;     // Another machine serves it.
    bool ejectable = false; // It is on a disk that can be ejected.
    bool operator==(const Volume &) const = default;
  };

  struct Options {
    // A favorite or volume was opened, or the Trash (kTrash).
    std::function<void(const std::string &path)> opened;

    // A favorite or volume is to be opened aside from the folder shown, in another tab: a middle
    // press on it, or Open in New Tab in its context menu.
    std::function<void(const std::string &folder)> aside;

    // Files were dropped on the Trash.
    std::function<void(std::vector<std::string> paths)> trashed;

    // A person added, removed or moved a favorite (favorites()).
    std::function<void()> changed;

    // Files were dropped on a favorite or volume, to be moved into it (`cut`) or copied.
    std::function<void(ui::files::FileList files, std::string folder)> filed;

    // Files were dropped among the favorites. The folders among them are to be added at `at`
    // (add()), which only the owner can tell from files.
    std::function<void(std::vector<std::string> paths, size_t at)> dropped;

    // Whether a path dragged from this window is a folder, so that dragging only files is refused
    // before they are dropped among the favorites.
    std::function<bool(const std::string &path)> folder;

    // What a volume's context menu has after its own items, as a share's Disconnect or a disk's
    // Eject, or nothing.
    std::function<std::vector<ui::Element>(const Volume &)> volumeMenu;

    // Dragging the splitter changed the width (width()).
    std::function<void()> resized;
  };

  explicit Sidebar(Options options) : options_(std::move(options)) {}
  Sidebar(const Sidebar &) = delete;
  Sidebar &operator=(const Sidebar &) = delete;

  // The favorites, in order, by path. Those given that are not absolute paths are left out, and so
  // is one given again.
  const std::vector<std::string> &favorites() const { return favorites_; }
  void favorites(const std::vector<std::string> &paths);

  // The volumes, which are shown by name in the locale's order.
  void volumes(std::vector<Volume> volumes, const locale::Locale &locale);

  // Whether a folder is a favorite, comparing paths as volumes do.
  bool holds(std::string_view path) const;

  // Adds folders before the favorite at `at`, or after the last, moving there any that are
  // favorites already; and removes them. Each tells Options::changed if it changed anything.
  void add(const std::vector<std::string> &paths, size_t at = SIZE_MAX);
  void remove(const std::vector<std::string> &paths);

  // The width a person gave it, which it is drawn at where the window has room.
  float width() const { return width_.get(); }
  void width(float width);

  // The list, and the splitter after it, for the left of a row `room` units wide. `folder` is the
  // folder shown, or kTrash, whose row is selected, except while the list is `focused` and a person
  // moves the selection. `owner` guards the actions declared.
  std::vector<ui::Element> view(const std::string &folder, bool focused, float room,
                                const ui::Lifetime &owner);

private:
  // What a row of the list is: a heading, the favorite or volume at an index, or the Trash.
  struct Place {
    enum class Kind : uint8_t { Heading, Favorite, Volume, Trash } kind = Kind::Heading;
    size_t index = 0;
  };
  size_t count() const;
  Place place(size_t row) const;
  std::string pathOf(size_t row) const;
  ui::TableRow row(size_t index) const;
  ui::Icon iconOf(std::string_view path) const;
  std::optional<size_t> rowOf(std::string_view path) const;

  std::vector<ui::Element> menu(std::optional<size_t> row, const ui::Lifetime &owner);
  std::optional<ui::DragOut> drag(size_t row) const;
  ui::TableDrop dropping(const ui::TableSpot &at, const ui::DragOffer &offer) const;
  void drop(const ui::TableSpot &at, uint8_t action, std::vector<window::ClipboardItem> items);

  // The folder a row stands for: the favorite or volume there, or empty for none.
  std::string folderAt(std::optional<size_t> row) const;
  // Which favorite a drop near a gap between rows goes before.
  size_t landing(size_t gap) const;
  // The favorites once `paths` are added at `at`.
  std::vector<std::string> with(const std::vector<std::string> &paths, size_t at) const;
  void change(std::vector<std::string> favorites);

  Options options_;
  std::vector<std::string> favorites_;
  std::vector<Volume> volumes_;
  ui::State<std::optional<size_t>> selected_{std::nullopt};
  ui::State<float> width_{kWidth};
  // The folder whose row was last selected, or empty once the rows have changed.
  std::string shown_;
};
} // namespace desktop::files
