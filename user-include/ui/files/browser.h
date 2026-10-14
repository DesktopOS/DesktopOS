#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <vector>

// Browsing folders: what the Files application and the open and save dialogs share. A Browser
// holds a folder's listing, the way it is sorted and filtered, the selection and the history of
// folders shown, and declares the toolbar, address bar and table that show them. It reads nothing
// itself: its owner lists folders when it asks (see ui/files/listing.h), so everything here runs on
// the build machine's tests too. See library/ui/files.md.
namespace desktop::ui::files {

// One name in a folder.
struct Entry {
  std::string name;
  bool folder = false;
  uint64_t size = 0;     // bytes; nothing for a folder
  uint64_t modified = 0; // Unix seconds, or zero when the volume does not record it

  // Hidden by the Unix convention: its name begins with a dot. No volume here records a hidden
  // attribute.
  bool hidden() const { return name.starts_with('.'); }
};

// What listing a folder found: its entries, or why it could not be listed. `file` says the path
// names a file rather than a folder.
struct Listing {
  enum class Status : uint8_t { Listed, NotFound, File, Failed };
  Status status = Status::Failed;
  std::vector<Entry> entries;
};

// Paths are absolute and written with single slashes, without a trailing one except for the root.
//
// `path` made absolute against `base`, with empty, `.` and `..` components resolved, as a person
// typing into an address bar expects. `..` at the root stays at the root.
Export std::string normalize(std::string_view path, std::string_view base = "/");
// The folder holding a path, or the root for the root.
Export std::string parent(std::string_view path);
// A path's last component, or empty for the root.
Export std::string leaf(std::string_view path);
Export std::string join(std::string_view folder, std::string_view name);

// The columns a browser's table shows, by the keys its sort names.
inline constexpr std::string_view kName = "name";
inline constexpr std::string_view kSize = "size";
inline constexpr std::string_view kModified = "modified";

// Sorts entries by a column: folders before files, whichever way, and within each the column's
// order, ignoring case for names; ties go by name. Descending turns each group's order around,
// ties included.
Export void sort(std::vector<Entry> &entries, const TableSort &by);

// A file's size as a person reads it: "512 bytes", "1.5 KB", "12 KB", "3.4 MB", with one decimal
// below ten of a unit, in units of 1024.
Export std::string formatSize(uint64_t bytes);
// A time as local date and minute, "2026-10-14 09:30", or empty for zero.
Export std::string formatTime(uint64_t seconds);

// A kind of file a dialog offers, by its name's extension: "Pictures" for png, jpg, jpeg and bmp.
// No extensions means every file.
struct Filter {
  std::string name;
  std::vector<std::string> extensions; // without the dot, lower case

  // Whether a file name ends in one of the extensions, ignoring case.
  Export bool matches(std::string_view file) const;
  // As the dialog's list shows it: "Pictures (*.png, *.jpg)".
  Export std::string label() const;
};

// The folders a browser has shown, for going back and forward through them.
class Export History {
public:
  // Shows a new folder after the current one, forgetting those that were forward of it. A folder
  // the same as the current one is not added again.
  void visit(std::string path);
  bool canBack() const { return at_ > 0; }
  bool canForward() const { return at_ + 1 < paths_.size(); }
  // Moves back or forward, returning the folder there.
  std::string back();
  std::string forward();
  const std::string &current() const;

private:
  std::vector<std::string> paths_;
  size_t at_ = 0;
};

// A folder's contents shown in a table under a toolbar of Back, Forward and Up and an address bar.
// Navigation asks the owner to list a folder through `load`, and the owner gives the listing back
// to listed(); until then the browser shows the folder it had. Activating a folder opens it, and
// activating a file goes to `opened`. Everything belongs to one UI thread.
class Export Browser {
public:
  struct Options {
    // Lists `path` and calls listed() with the same `request`, now or later. An owner that has
    // stopped need not answer.
    std::function<void(std::string path, uint64_t request)> load;

    // A file was opened: double-clicked, or Enter pressed on it.
    std::function<void(const Entry &)> opened;

    // The selection changed, by input or by a listing arriving.
    std::function<void()> selected;

    // Another folder is shown, as an owner following the folder's contents needs to know.
    std::function<void(const std::string &folder)> shown;
  };

  explicit Browser(Options options);
  Browser(const Browser &) = delete;
  Browser &operator=(const Browser &) = delete;

  // Shows a folder, adding it to the history; a relative path is taken from the folder shown. A
  // path naming a file shows its folder with the file selected. A path that cannot be listed shows
  // `fallback` instead when there is one, and otherwise leaves the folder shown as it is and
  // reports why in status().
  void go(std::string_view path, std::string fallback = {});
  void back();
  void forward();
  // Shows the folder holding this one, with this one selected.
  void up();
  // Lists the folder shown again, keeping the selection and the scroll, unless another folder is
  // being listed. The folder shown having been removed shows the nearest folder above it instead.
  void refresh();

  // A listing load() was asked for. One for a request since superseded is ignored.
  void listed(uint64_t request, Listing listing);

  // Whether names beginning with a dot are shown, and which files: folders are always shown.
  void showHidden(bool shown);
  bool showsHidden() const { return showHidden_; }
  void filter(Filter filter);

  // The folder shown, and its entries as the table shows them: filtered and sorted.
  const std::string &folder() const { return folder_; }
  const std::vector<Entry> &shown() const { return shown_; }
  const Entry *selection() const;
  // Selects the shown entry with this name, or nothing.
  void select(std::string_view name);
  // The entry with this name in the folder, shown or not.
  const Entry *find(std::string_view name) const;
  bool loading() const { return pending_ != 0; }
  bool canBack() const { return history_.canBack(); }
  bool canForward() const { return history_.canForward(); }
  bool canUp() const { return !folder_.empty() && folder_ != "/"; }

  // What the status line says: how many items there are, how many are hidden, or why a folder
  // could not be shown.
  std::string status() const;
  // Says something in the status line until the next folder is listed, as an application does
  // about a file it cannot open.
  void report(std::string message) { message_ = std::move(message); }

  // The toolbar and address bar over the table, filling what it is given, as a column keyed `key`.
  // `owner` guards the actions it declares.
  Element view(std::string key, const Lifetime &owner);
  // The table alone, and the toolbar row alone, for an owner arranging them itself.
  Element table(std::string key, const Lifetime &owner);
  Element toolbar(std::string key, const Lifetime &owner);

  // Opens the selected entry: a folder is shown, and a file goes to `opened`.
  void open();

  TableSort sorting() const { return sort_.get(); }
  void sortBy(TableSort by);

private:
  void request(std::string path, std::string select, bool visit);
  void rebuild();
  void openEntry(const Entry &entry);

  Options options_;
  History history_;
  std::string folder_;
  std::vector<Entry> entries_; // as listed
  std::vector<Entry> shown_;   // filtered and sorted
  State<std::optional<size_t>> selected_{std::nullopt};
  State<TableSort> sort_{TableSort{std::string(kName), false}};
  State<std::string> address_{std::string()};
  bool showHidden_ = true;
  Filter filter_;
  std::string message_;

  // The request a listing must answer to be shown, and what to do when it arrives: the folder it
  // is of, the name to select, and whether the folder joins the history.
  uint64_t requests_ = 0, pending_ = 0;
  std::string pendingPath_, pendingSelect_, pendingFallback_;
  bool pendingVisit_ = false;
  // The request is for a folder above one found removed, which goes on up if it is gone too.
  bool pendingGone_ = false;
};
} // namespace desktop::ui::files
