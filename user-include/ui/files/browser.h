#pragma once
#include <array>
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <locale/locale.h>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <vector>
#include <window/clipboard.h>

// Browsing folders: what the Files application and the open and save dialogs share. A Browser
// holds a folder's listing, the way it is sorted and filtered, the selection and the history of
// folders shown, and declares the toolbar, address bar and tables that show them. It reads nothing
// itself: its owner lists folders when it asks (see ui/files/listing.h), so everything here runs on
// the build machine's tests too. See library/ui/files.md.
namespace desktop::ui::files {

// One name in a folder.
struct Entry {
  std::string name;
  bool folder = false;
  uint64_t size = 0;     // bytes; nothing for a folder
  uint64_t modified = 0; // Unix seconds, or zero when the volume does not record it

  // Bytes of the volume it takes, less than `size` for a file with holes.
  uint64_t allocated = 0;

  // What its type is called, such as "PNG picture" or "Folder".
  std::string type;

  // Hidden by the Unix convention: its name begins with a dot. No volume here records a hidden
  // attribute.
  bool hidden() const { return name.starts_with('.'); }
};

// An entry as a browser's table shows it: its path, how many folders down from the folder shown it
// is, and, for a folder, whether its contents are shown beneath it.
struct Item : Entry {
  std::string path;
  unsigned depth = 0;
  bool open = false;
};

// What listing a folder found: its entries, or why it could not be listed. `file` says the path
// names a file rather than a folder.
struct Listing {
  enum class Status : uint8_t { Listed, NotFound, File, Failed };
  Status status = Status::Failed;
  std::vector<Entry> entries;
  // The volume the folder is on, as stat() numbers it, or zero if that is not known.
  uint64_t device = 0;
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
// Where a name's extension begins, at its dot: nowhere, which is the name's end, for a folder's
// name and for one whose only dot begins it.
Export size_t extensionAt(std::string_view name, bool folder);
// A name as it was typed, without the spaces around it.
Export std::string trimmed(std::string_view text);

// The columns a browser's table shows, by the keys its sort names.
inline constexpr std::string_view kName = "name";
inline constexpr std::string_view kSize = "size";
inline constexpr std::string_view kType = "type";
inline constexpr std::string_view kModified = "modified";
// The folder an entry is in, by its path from the one shown, while something is sought.
inline constexpr std::string_view kFolder = "folder";

// Sorts entries by a column: folders before files, whichever way, and within each the column's
// order. Names and types go by the locale's collation, with runs of digits by their value, so file2
// comes before file10; ties go by name. Descending turns each group's order around, ties included.
Export void sort(std::vector<Entry> &entries, const TableSort &by, const locale::Locale &locale);

// A file's size as a person reads it, in the locale's numbers: "512 bytes", "1.5 KB", "12 KB",
// "3.4 MB", with one decimal below ten of a unit, in units of 1024.
Export std::string formatSize(uint64_t bytes, const locale::Locale &locale);
// A time as the locale writes a short local date and time, "10/14/2026, 9:30 AM" in en-US, or
// empty for zero.
Export std::string formatTime(uint64_t seconds, const locale::Locale &locale);

// Whether `path` is `folder` or within it, comparing names as volumes do, ignoring case.
Export bool within(std::string_view path, std::string_view folder);

// The name a file pasted where `name` is taken tries on its `attempt`th try: the name itself, then
// "report copy.txt", "report copy 2.txt" and so on, keeping its extension last (extensionAt).
Export std::string pasteName(std::string_view name, bool folder, unsigned attempt);

// Files cut or copied, by path, as the clipboard holds them for a paste, in the clipboard format
// of files cut or copied (window/clipboard.h): "cut" or "copy", then each path, separated by NULs.
using FileList = window::ClipboardFiles;
inline constexpr std::string_view kClipboardFiles = window::kClipboardFiles;

// What cutting or copying files puts on the clipboard: the files in kClipboardFiles, and their
// paths as plain text, a line each, for pasting into text, unless the two would exceed
// window::kMaximumClipboardBytes.
Export std::vector<window::ClipboardItem> clipboardItems(const FileList &files);
// The files kClipboardFiles data names, each absolute path made normal, or nothing when it names
// none.
Export std::optional<FileList> parseClipboard(std::string_view data);

// file: URIs, one a line, each line ending in CR LF, as RFC 2483 lists them for other programs.
inline constexpr std::string_view kUriList = "text/uri-list";

// What dragging files carries (library/ui/files.md#dragging-and-dropping): the files in
// kClipboardFiles, marked "copy" since a drop's action, not the mark, says whether they move; their
// file: URIs in kUriList, with every byte but a letter, digit, slash and "-._~" percent-encoded;
// and their paths as plain text, a line each. The plain text, and then the URIs, are left out when
// with `reserve` bytes more, such as the paths the drag hands over, they would exceed
// window::kMaximumClipboardBytes.
Export std::vector<window::ClipboardItem> dragItems(const std::vector<std::string> &paths,
                                                    size_t reserve = 0);

// Of files dropped into a folder, those a drop would change: a folder is not put into itself or a
// folder within it, and a move leaves those already in the folder where they are.
Export std::vector<std::string> landed(const std::vector<std::string> &paths,
                                       std::string_view folder, bool move);

// The row to select in a table of `count` once those selected, from `first` to `last`, have gone:
// the nearest after them that `stays`, or else before them, or none.
Export std::optional<size_t> beside(size_t first, size_t last, size_t count,
                                    const std::function<bool(size_t row)> &stays);

// A kind of file a dialog offers, by its name's extension: "Pictures" for png, jpg, jpeg and bmp.
// No extensions means every file.
struct Filter {
  std::string name;
  std::vector<std::string> extensions; // without the dot, lower case
  // Whether it matches no file at all, so that only folders are shown, as a Choose Folder dialog's.
  bool foldersOnly = false;

  // Whether a file name ends in one of the extensions, ignoring case.
  Export bool matches(std::string_view file) const;
  // As the dialog's list shows it: "Pictures (*.png, *.jpg)".
  Export std::string label() const;
};

// What a browser looks for below the folder it shows: entries whose names hold what was typed,
// ignoring case. See library/ui/files.md#searching.
struct Query {
  std::string folder;
  // Only these and what they hold, as files just moved or made are looked at, rather than
  // everything below the folder.
  std::vector<std::string> paths;
  std::string text;
  // Files whose contents hold it too, those in the folder itself among them.
  bool contents = false;
  // Whether names beginning with a dot, and what is in folders with such names, are looked at.
  bool hidden = true;
  // Which files; folders are always looked for.
  Filter filter;
  // Folders passed over with everything in them.
  std::vector<std::string> without;
};

// Some of what a search found, as it goes on.
struct Found {
  std::vector<Item> items;
  bool done = false; // There is no more to come.
  bool cut = false;  // It ended at as many as it finds.
  size_t unread = 0; // Folders and files that could not be read, besides those said before.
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

// How a browser shows a folder: its entries as large icons, in the order they are sorted; as rows
// with their details, which a folder's contents can be shown beneath; or as the last of columns,
// one for each folder it is within, with another for a folder selected in it.
enum class View : uint8_t { Icons, Details, Columns };

// The keys of the command that goes from something found to the folder it is in.
inline constexpr std::string_view kLocateKeys = "Super+R";

// A folder's contents under a toolbar of Back, Forward and Up and an address bar, in one of three
// views. Navigation asks the owner to list a folder through `load`, and the owner gives the listing
// back to listed(); until then the browser shows the folder it had. Activating a folder opens it,
// and activating a file goes to `opened`. As an outline, a folder's contents can be shown beneath
// it in the details view, listed the same way, as are the other folders of the column view.
// Everything belongs to one UI thread.
class Export Browser {
public:
  struct Options {
    // Lists `path` and calls listed() with the same `request`, now or later. An owner that has
    // stopped need not answer.
    std::function<void(std::string path, uint64_t request)> load;

    // Looks for something below the folder shown, in place of what it was looking for, and calls
    // found() with the same `request` as it finds it, now or later. A query with paths, whose
    // request is the last one's, is looked for besides that. Without a query, it ends what is under
    // way. Without this, typing in the search field only narrows the folder shown.
    std::function<void(std::optional<Query> query, uint64_t request)> search;

    // A file was opened: double-clicked, or Enter pressed on it.
    std::function<void(const Item &)> opened;

    // Enter was pressed with several entries selected. Without it, only the one the keyboard is on
    // is opened.
    std::function<void(std::vector<Item>)> several;

    // A folder was opened aside from the one shown, as in another tab: a middle press on it in the
    // table, or on a part of the path. Without it, a middle press does nothing.
    std::function<void(const std::string &folder)> aside;

    // The folder `~` stands for in the address bar.
    std::string home = "/Home";

    // The selection changed, by input or by a listing arriving.
    std::function<void()> selected;

    // Another folder is shown, as an owner following the folder's contents needs to know.
    std::function<void(const std::string &folder)> shown;

    // Folders in the details view show a triangle that shows their contents beneath them, as an
    // outline.
    bool outline = false;

    // More than one entry may be selected (Table::selection), and dragging one of them drags them
    // all.
    bool multiple = false;

    // The other folders whose contents are shown changed (opened()), as an owner following their
    // contents needs to know.
    std::function<void()> outlined;

    // The items of the table's context menu, which a secondary press opens after selecting the row
    // under it, or none (Table::menu).
    std::function<std::vector<Element>()> menu;

    // Dragging a divider changed the widths of the details' columns (columnWidths()), or of one of
    // the column view's (columnWidth()).
    std::function<void()> resized;

    // The toolbar has a button for each view. Without, only the owner changes it (viewAs()).
    bool views = false;

    // One of those buttons changed the view, for an owner that keeps it.
    std::function<void()> viewed;

    // A press on a header, or sortOn() or reverse(), changed what the entries are sorted by
    // (sorting()).
    std::function<void()> sorted;

    // Rows dragged out of the table carry their entries (dragItems), to be moved or copied: a
    // selected row carries every selected entry (selectedPaths()).
    bool drag = false;

    // Files dropped on the table, dragged from this browser or another window: those that would
    // not stay where they are, the folder they go into, and, as a paste has it, whether they move
    // (`cut`) or are copied. Without it nothing is dropped on the table. See
    // library/ui/files.md#dragging-and-dropping.
    std::function<void(FileList files, std::string folder)> dropped;

    // Another name was typed for the entry at `path`, whose name edit() has a field in place of.
    // Answers why it is refused, a sentence shown beneath the field, or nothing once it is taken
    // up. Without it no name is edited.
    std::function<std::string(const std::string &path, const std::string &name)> renamed;

    // How names sort and sizes and times are written: en-US by default. An owner following the
    // region settings gives it theirs, and conventions() gives it a change.
    locale::Locale locale;

    // The picture a row shows, and a drag of it carries, in place of the folder or the page:
    // Icon::None keeps those, as it does without this. Files shows a share's mount point so.
    std::function<Icon(const Item &)> icon;

    // The picture made of what an item holds that its tile shows in place of its icon, once there
    // is one, or null. Asked as the tile is drawn; inView() says what tiles are.
    std::function<std::shared_ptr<const Thumbnail>(const Item &)> thumbnail;

    // What view() shows between the table and the status line for now, or nothing, as how far a
    // copy has come (Organizer::notice).
    std::function<std::optional<Element>()> notice;

    // What view() shows to the left of the table, from the left, as Files' sidebar and the splitter
    // beside it, or nothing.
    std::function<std::vector<Element>()> beside;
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
  // Lists the folder shown again, and each other folder whose contents are shown, keeping the
  // selection and the scroll. The folder shown waits for a listing of it or a navigation already
  // under way, and is then listed again unless another folder is shown. The folder shown having
  // been removed shows the nearest folder above it instead.
  void refresh();
  // Lists one of those folders again: the folder shown, as refresh() does, or another, which closes
  // in the outline if it can no longer be listed.
  void refresh(std::string_view folder);
  // Lists them all as refresh() does, and looks again for what is sought.
  void reload();

  // How the folder is shown, as an owner keeps it between runs. Changing it keeps the folder and
  // the selection, and does not run `viewed`. While something is sought the folder is shown as
  // details, and this is how it is shown after.
  View viewAs() const { return view_; }
  void viewAs(View view);

  // How large the pictures of the icons view are, in units each way: one of kIconSizes. Another
  // size is taken as the nearest of them. resizeIcons() takes that many steps through them, and
  // answers whether it changed.
  static constexpr std::array<float, 4> kIconSizes = {32, 64, 96, 128};
  float iconSize() const { return iconSize_; }
  void iconSize(float size);
  bool resizeIcons(int steps);

  // The items of the icons view whose tiles are in view, in order, as `tree`, which shows view(),
  // was last laid out. None in another view.
  std::vector<const Item *> inView(const Tree &tree) const;

  // Shows a folder's contents beneath it in the outline of the details view, listing it, or hides
  // them along with those of every folder within it. `path` names a folder the table shows.
  void disclose(std::string_view path, bool open);
  // The other folders whose contents are shown, by path: beneath them in the outline, or in the
  // other columns.
  std::vector<std::string> opened() const;

  // A listing load() was asked for. One for a request since superseded is ignored.
  void listed(uint64_t request, Listing listing);

  // Whether names beginning with a dot are shown, and which files: folders are always shown.
  void showHidden(bool shown);
  bool showsHidden() const { return showHidden_; }
  void filter(Filter filter);

  // Opens a field in the toolbar, with the keyboard in it, for what is sought: the folder shown is
  // narrowed to the entries whose names hold what is typed there, ignoring case, in details without
  // the outline, and what Options::search finds below it is shown under them. The first entry is
  // selected until a person selects one, and Enter opens the selection. widen() closes it, as
  // showing another folder does, and selects the folder shown that holds what was selected.
  // See library/ui/files.md#searching.
  void narrow();
  void widen();
  bool narrowing() const { return asked_ != 0; }
  static constexpr std::string_view kSearch = "search"; // the field's key
  // Whether something is typed there.
  bool seeking() const { return !sought_.get().empty(); }
  // Whether files whose contents hold it are found too, which starts off each time the field opens.
  bool contents() const { return contents_.get(); }
  void contents(bool sought);
  // What a search found. What answers a request since superseded is ignored.
  void found(uint64_t request, Found found);
  // Files are no longer where they were, or are where nothing was: found entries at the first, or
  // within them, go, and the second are looked at. Does nothing while nothing is sought.
  void changed(const std::vector<std::string> &gone, std::vector<std::string> made);
  // Whether what is selected is the first entry, selected as something was sought, rather than what
  // a person selected.
  bool leading() const { return led_; }
  // Shows the folder holding an entry, with the entry selected: Show in Folder, on kLocateKeys.
  void locate(const std::string &path);

  // The folder shown, which among columns is the one the selection is in, and its entries as its
  // table shows them: filtered and sorted, with the contents of each folder opened in the outline
  // beneath it, or, while something is sought, with what was found below the folder after them.
  const std::string &folder() const { return folder_; }
  const std::vector<Item> &shown() const { return pane().shown; }
  // The selected item the keyboard is on, which is the one selected when there is only one.
  const Item *selection() const;
  // Every selected item, in the table's order.
  std::vector<const Item *> selectedItems() const;
  // The paths of the selected items in the table's order, leaving out any within a selected
  // folder, which goes with it: what cutting, copying, dragging and deleting them acts on.
  std::vector<std::string> selectedPaths() const;
  // Selects the shown entry in the folder with this name, or nothing.
  void select(std::string_view name);
  // Selects the shown item with this path, or nothing.
  void selectPath(std::string_view path);
  // Selects the shown items with these paths, with the keyboard on `current`, or on the first of
  // them shown when `current` is not. Only the first is selected unless Options::multiple.
  void selectPaths(const std::vector<std::string> &paths, std::string_view current = {});
  // Entries are on their way out, as those being deleted are, and are no longer selected. With
  // nothing else selected, the one in the row after the last of them is, or else before the first.
  void leave(const std::vector<std::string> &paths);
  // Selects the items with these paths alone, each once the table shows it, as entries just made or
  // renamed are once their folder is listed again: at once if it does already. Showing another
  // folder, or something else being selected once any of them is, forgets the rest.
  void reveal(std::vector<std::string> paths);

  // Has a field in place of the name of the entry at `path`, now or once it is listed, holding the
  // name with all but its extension selected. Enter, or the keyboard going elsewhere, gives what
  // was typed to Options::renamed, unless it is the name already; Escape, showing another folder or
  // view, and the entry going leave the name as it is.
  void edit(std::string path);
  bool editing() const { return editing_ != nullptr; }
  // Ends that as the keyboard going elsewhere does: a name that is refused is left as it was, and
  // the status line says why.
  void finishEdit();
  // The entry with this name in the folder, shown or not: spelled so, or else ignoring case, as
  // volumes compare names.
  const Entry *find(std::string_view name) const;
  // The same in `folder`: the folder shown, one of opened(), or one something found is in, of which
  // only what was found is known.
  const Entry *find(std::string_view folder, std::string_view name) const;
  // Whether every name in `folder` is known, as they are in the first two.
  bool lists(std::string_view folder) const;
  bool loading() const { return pending_ != 0; }
  bool canBack() const { return history_.canBack(); }
  bool canForward() const { return history_.canForward(); }
  bool canUp() const { return !folder_.empty() && folder_ != "/"; }

  // What the status line says: how many items there are, whether more are being looked for, how
  // many are selected, when more than one is, and what the files among them come to, how many are
  // hidden and how much room the volume has, or why a folder could not be shown.
  std::string status() const;
  // How many bytes are free on the volume of `folder`, for the status line, once its owner knows.
  void room(std::string_view folder, uint64_t bytes);
  // Says something in the status line until another folder is shown, as an application does about
  // a file it cannot open.
  void report(std::string message) { message_ = std::move(message); }
  // Says what is under way in the status line, in place of anything else, until it is cleared
  // with an empty message, as a paste does as it begins.
  void busy(std::string activity) { activity_ = std::move(activity); }

  // Paths whose rows are dimmed, as files cut and not yet pasted are.
  void dim(std::set<std::string> paths) { dimmed_ = std::move(paths); }

  // The widths the details' columns have been dragged to, by column key (kName and the others), as
  // an owner keeps them between runs and gives them back.
  const TableWidths &columnWidths() const { return widths_.get(); }
  void columnWidths(TableWidths widths) { widths_.set(std::move(widths)); }

  // The width one of the column view's was last dragged to, which new ones take.
  float columnWidth() const { return columnWidth_; }
  void columnWidth(float width);

  // The toolbar and address bar over the entries, filling what it is given, as a column keyed
  // `key`. `owner` guards the actions it declares.
  Element view(std::string key, const Lifetime &owner);
  // The entries alone, keyed kEntries, and the toolbar row alone, for an owner arranging them
  // itself.
  static constexpr std::string_view kEntries = "files";
  Element entries(const Lifetime &owner);
  Element toolbar(std::string key, const Lifetime &owner);
  // The table the keyboard belongs in, as Tree::find and ui::names find it: the entries, or among
  // columns the one for the folder shown.
  std::string keyboard() const;

  // Opens the selected entry: a folder is shown, and a file goes to `opened`. Several go to
  // Options::several.
  void open();

  // A path as a person types one, with a `~` it begins with, alone or before a slash, made the home
  // folder.
  std::string expand(std::string_view typed) const;

  // Where files dropped on the table go, for the row at an index or for none below the rows: into a
  // folder, into the folder holding a file, and into the folder shown below the rows. `row` is the
  // folder's row, drawn as where they go, and none for the folder shown.
  struct Landing {
    std::string folder;
    std::optional<size_t> row;
  };
  Landing landing(std::optional<size_t> row) const;

  // What a drop of what `offer` holds on the row at an index would do: a move when it is offered,
  // and otherwise a copy, of files in kClipboardFiles. None without Options::dropped, and where a
  // drag from this window would leave every file where it is or put a folder into itself.
  TableDrop dropping(std::optional<size_t> row, const DragOffer &offer) const;
  // The drop itself, which goes to Options::dropped.
  void drop(std::optional<size_t> row, uint8_t action, std::vector<window::ClipboardItem> items);

  // What the entries are sorted by, one of the columns above, as an owner keeps it between runs
  // and gives it back. Sorting by kFolder lasts as long as something is sought, and Options::sorted
  // does not hear of it.
  TableSort sorting() const { return sort_.get(); }
  void sortBy(TableSort by);
  // Sorts by a column as a press on its header does, which turns the order around when it is the
  // one sorted by; and turns it around. Both tell Options::sorted.
  void sortOn(std::string_view column);
  void reverse();

  // Sorts and writes the table by another locale's conventions.
  void conventions(locale::Locale locale);
  const locale::Locale &conventions() const { return options_.locale; }

private:
  // The picture a row shows: the owner's (Options::icon), or the folder or the page.
  Icon iconOf(const Item &item) const;
  // The paths of every selected item, in the table's order.
  std::vector<std::string> selectedPathsShown() const;

  // A folder's entries as they are shown, and which are selected. The icons and details views have
  // one, for the folder shown. The column view has one for each folder from the root to that one,
  // each with the next selected in it, and one more for a folder selected alone in the last.
  struct Pane {
    std::string folder;
    std::vector<Item> shown; // filtered and sorted
    State<std::optional<size_t>> selected{std::nullopt};
    State<std::set<size_t>> selection{std::set<size_t>()};
    State<float> width;  // as a column
    bool filled = false; // `shown` is what its folder's listing comes to
    Pane(std::string folder, float width) : folder(std::move(folder)), width(width) {}
  };
  const Pane &pane() const { return *panes_[current_]; }
  Pane &pane() { return *panes_[current_]; }

  void request(std::string path, std::string select, bool visit, bool refresh = false);
  void requestOpened(const std::string &path);
  void listedOpened(const std::string &path, Listing listing);
  void close(std::string_view path);

  // Makes `folder` the one shown, with the entries listed for it.
  void settle(std::string folder, std::vector<Entry> entries);
  // Has the address bar show the folder, and be done with being edited.
  void arrived();
  // Shows a folder this one is within, with the folder on the way to this one selected in it.
  void ascend(const std::string &path, const std::string &child);

  // Fills every pane again, as after a change to how entries are sorted or filtered.
  void rebuild();
  void load(size_t index);
  void add(Pane &pane, const std::vector<Entry> &entries, const std::string &folder,
           unsigned depth);
  static void select(Pane &pane, std::set<size_t> rows, std::optional<size_t> keyboard);

  // Whether an entry is shown at all, and whether what is sought keeps one in the folder shown.
  bool visible(const Entry &entry) const;
  bool kept(const Entry &entry) const;

  // Lays the folder out in the view chosen, or as details while something is sought. Whether that
  // is another than it had, whose panes are then filled.
  bool layOut();
  // Selects these, or for those the table does not show, the nearest folder it shows holding each.
  void reselect(const std::vector<std::string> &paths, const std::string &current);

  // What is typed in the search field changed; has the owner look for it, or stop; and what asking
  // for it, or for what is at `paths` alone, takes.
  void narrowed();
  void seek();
  Query query(std::vector<std::string> paths) const;
  // Selects the first entry, unless a person selected one.
  void lead();
  // Is done with what is sought and what was found.
  void forget();
  // What the entries are sorted by, or how they compare, changed.
  void arrangeFound();
  void resorted();

  // What was typed in the address bar changed: lists the folder it is in, to complete it from.
  void typing();
  // The folder what is typed there is in, and the name begun there, or nothing to complete.
  struct Begun {
    std::string folder;
    std::string name;
    size_t at = 0; // where the name begins
  };
  std::optional<Begun> begun() const;
  // The entries of a folder listed for the table or for completing a path, or null.
  const std::vector<Entry> *entriesOf(const std::string &folder) const;
  Completion completion() const;

  // The column view: the panes there are for the folder shown, and then for a folder selected in
  // it, listing those not listed yet; going to another column, to the one after with its first
  // entry selected, and hearing that the selection in one changed; and scrolling one into view.
  void line();
  void arrange();
  void enter(size_t index);
  void onward();
  void chose(size_t index);
  void face(size_t index);

  Element paneTable(std::string key, size_t index, const Lifetime &owner);
  std::optional<DragOut> dragged(size_t index);
  Landing landing(const Pane &pane, std::optional<size_t> row) const;
  TableDrop dropping(const Pane &pane, std::optional<size_t> row, const DragOffer &offer) const;
  void drop(const Pane &pane, std::optional<size_t> row, uint8_t action,
            std::vector<window::ClipboardItem> items);
  void openEntry(const Item &item);

  Options options_;
  History history_;
  std::string folder_;
  std::vector<Entry> entries_; // of the folder shown, as listed
  // The view chosen, and the one the folder is shown in.
  View view_ = View::Details, layout_ = View::Details;
  float columnWidth_;
  float iconSize_ = kIconSizes.front();
  std::vector<std::unique_ptr<Pane>> panes_;
  size_t current_ = 0; // the pane of the folder shown
  // The column last to be scrolled into view, and how many times one has been.
  size_t faced_ = 0;
  uint64_t faces_ = 0;
  State<TableSort> sort_{TableSort{std::string(kName), false}};
  TableSort lasting_{std::string(kName), false}; // the last but for kFolder
  State<TableWidths> widths_{TableWidths{}};
  State<std::string> address_{std::string()};
  uint64_t arrivals_ = 0; // how many times a folder gone to has been shown (Crumbs::edition)
  bool showHidden_ = true;
  Filter filter_;
  State<std::string> sought_{std::string()}; // what is typed in the search field
  State<bool> contents_{false};              // whether it is looked for in files too
  uint64_t asked_ = 0;                       // how many times it was asked for, or 0 while closed
  bool led_ = false;                         // whether lead() made the selection
  // What was found below the folder shown, sorted, and the names in that folder of files whose
  // contents hold what is sought.
  std::vector<Item> found_;
  std::set<std::string, std::less<>> holding_;
  // The search: the request found() must answer; how many times it was asked of the owner and not
  // done; whether what is shown was found by the one before, which stays until this one has
  // something; whether something was looked at again, which may have been found already; and what
  // the status line says of it.
  struct Seeking {
    uint64_t request = 0;
    unsigned asked = 0;
    bool stale = false, again = false, cut = false;
    size_t unread = 0;
  } seeking_;
  std::optional<uint64_t> room_; // free on the volume of the folder shown
  // The folder being typed in the address bar, listed to complete it from.
  struct Completing {
    std::string folder;
    uint64_t request = 0;
    std::vector<Entry> entries;
  } completing_;
  std::string message_, activity_;
  std::set<std::string> dimmed_;
  // The name being edited: whose, what is typed, whether the entry has been shown since, and what
  // was refused and why.
  struct Editing {
    std::string path;
    State<std::string> name;
    bool shown = false;
    std::string refused, why;
  };
  std::unique_ptr<Editing> editing_;
  // Enter in the field: a name refused stays, with why.
  void acceptEdit();
  std::string offerEdit();
  // Ends it once the entry has gone.
  void followEdit();
  std::optional<TableEdit> editIn(const Pane &pane, const Lifetime &owner);

  // What reveal() waits to select, and which of it is selected while the rest is waited for.
  std::vector<std::string> revealing_;
  std::set<std::string> revealed_;

  // The folders opened in the outline, or the column view's other than the one shown, by path: the
  // listing each waits for, and its contents once listed.
  struct Opened {
    uint64_t request = 0;
    std::optional<std::vector<Entry>> entries;
  };
  std::map<std::string, Opened, std::less<>> opened_;
  bool openedChanged_ = false; // since the owner last heard of it, among columns

  // The request a listing must answer to be shown, and what to do when it arrives: the folder it
  // is of, the name to select, and whether the folder joins the history.
  uint64_t requests_ = 0, pending_ = 0;
  std::string pendingPath_, pendingSelect_, pendingFallback_;
  bool pendingVisit_ = false;
  // The request is for a folder above one found removed, which goes on up if it is gone too.
  bool pendingGone_ = false;
  // The request lists the folder shown again rather than going to one.
  bool pendingRefresh_ = false;
  // The folder shown may have changed since it was last asked for, while a listing was under way.
  bool missed_ = false;
  // How many times a folder shown has been listed again, which is when what was deleted goes.
  uint64_t relisted_ = 0;
};
} // namespace desktop::ui::files
