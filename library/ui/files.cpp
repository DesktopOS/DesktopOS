#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem/name.h>
#include <iterator>
#include <ui/files/browser.h>
#include <ui/files/dialog.h>
#include <utility>

// Browsing folders, and the open and save dialogs built on it. Nothing here reads a volume; see
// library/ui/files.md.
namespace desktop::ui::files {
namespace {
// As narrow as the Name column gets in a narrow window, where the others shrink instead.
constexpr float kLeastName = 140;

// How wide a column of the column view is, and how far one may be dragged.
constexpr float kColumnWidth = 200;
constexpr float kLeastColumn = 100;
constexpr float kMostColumn = 800;

// How wide the search field is, and how narrow the column of the folders found entries are in gets.
constexpr float kSearchWidth = 140;
constexpr float kLeastFolder = 100;

char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

// Orders names by the locale's collation, digits by value, then by their bytes where the collation
// finds them equal, so the order is total and the same every time.
int compareNames(std::string_view left, std::string_view right, const locale::Locale &locale) {
  if (auto order = locale.compare(left, right, true)) {
    return order;
  }
  return left.compare(right) < 0 ? -1 : (left == right ? 0 : 1);
}

// A path's components, without the slashes.
std::vector<std::string_view> components(std::string_view path) {
  std::vector<std::string_view> result;
  for (size_t at = 0; at < path.size();) {
    auto end = path.find('/', at);
    end = end == std::string_view::npos ? path.size() : end;
    if (end > at) {
      result.push_back(path.substr(at, end - at));
    }
    at = end + 1;
  }
  return result;
}

// A normal path's folders from the root down to it, itself included.
std::vector<std::string> lineage(std::string_view path) {
  std::vector<std::string> result{"/"};
  for (auto component : components(path)) {
    result.push_back(join(result.back(), component));
  }
  return result;
}

// What the status line says of a folder whose contents were to be shown.
std::string unreadable(const std::string &path) { return path + " could not be read."; }

// Whether a path is within a folder by the plain spelling of both, as the paths a browser keeps
// for its outline are spelled the same way.
bool beneath(std::string_view path, std::string_view folder) {
  return path.size() > folder.size() && path.starts_with(folder) &&
         (folder == "/" || path[folder.size()] == '/');
}

// The folder holding a path that is normal already.
std::string_view holder(std::string_view path) {
  auto slash = path.rfind('/');
  return path.substr(0, slash == 0 ? 1 : slash);
}

// Whether a path, or a folder it is within, is one of these, by their plain spelling.
bool covered(const std::set<std::string_view> &paths, std::string_view path) {
  for (; path.size() > 1; path = holder(path)) {
    if (paths.contains(path)) {
      return true;
    }
  }
  return paths.contains(path);
}

// Orders two folders, or two files, by a column, and by name where that is the same.
int compareEntries(const Entry &left, const Entry &right, std::string_view column,
                   const locale::Locale &locale) {
  int order = 0;
  if (column == kSize && left.size != right.size) {
    order = left.size < right.size ? -1 : 1;
  } else if (column == kModified && left.modified != right.modified) {
    order = left.modified < right.modified ? -1 : 1;
  } else if (column == kType) {
    order = compareNames(left.type, right.type, locale);
  }
  return order ? order : compareNames(left.name, right.name, locale);
}

// Whether one found entry comes before another. Several can have one name, so where they are tells
// them apart.
bool foundBefore(const Item &left, const Item &right, const TableSort &by,
                 const locale::Locale &locale) {
  if (left.folder != right.folder) {
    return left.folder;
  }
  int order =
      by.column == kFolder ? compareNames(holder(left.path), holder(right.path), locale) : 0;
  order = order ? order : compareEntries(left, right, by.column, locale);
  order = order ? order : compareNames(left.path, right.path, locale);
  return by.descending ? order > 0 : order < 0;
}
} // namespace

std::string normalize(std::string_view path, std::string_view base) {
  std::vector<std::string_view> components;
  auto append = [&](std::string_view value) {
    size_t at = 0;
    while (at <= value.size()) {
      auto end = value.find('/', at);
      if (end == std::string_view::npos) {
        end = value.size();
      }
      auto component = value.substr(at, end - at);
      at = end + 1;
      if (component.empty() || component == ".") {
        continue;
      }
      if (component == "..") {
        if (!components.empty()) {
          components.pop_back();
        }
      } else {
        components.push_back(component);
      }
    }
  };
  if (!path.starts_with('/')) {
    append(base);
  }
  append(path);
  std::string result;
  for (auto component : components) {
    result += '/';
    result += component;
  }
  return result.empty() ? "/" : result;
}

std::string parent(std::string_view path) {
  auto normal = normalize(path);
  auto slash = normal.rfind('/');
  return slash == 0 ? "/" : normal.substr(0, slash);
}

std::string leaf(std::string_view path) {
  auto normal = normalize(path);
  return normal == "/" ? std::string() : normal.substr(normal.rfind('/') + 1);
}

std::string join(std::string_view folder, std::string_view name) {
  return normalize(name, folder.empty() ? "/" : folder);
}

size_t extensionAt(std::string_view name, bool folder) {
  auto dot = name.rfind('.');
  return folder || dot == std::string_view::npos || dot == 0 ? name.size() : dot;
}

std::string trimmed(std::string_view text) {
  auto first = text.find_first_not_of(' ');
  if (first == std::string_view::npos) {
    return {};
  }
  return std::string(text.substr(first, text.find_last_not_of(' ') - first + 1));
}

void sort(std::vector<Entry> &entries, const TableSort &by, const locale::Locale &locale) {
  std::stable_sort(entries.begin(), entries.end(), [&](const Entry &left, const Entry &right) {
    if (left.folder != right.folder) {
      return left.folder;
    }
    int order = compareEntries(left, right, by.column, locale);
    return by.descending ? order > 0 : order < 0;
  });
}

std::string formatSize(uint64_t bytes, const locale::Locale &locale) {
  if (bytes < 1024) {
    return locale.integer(static_cast<int64_t>(bytes)) + (bytes == 1 ? " byte" : " bytes");
  }
  static constexpr const char *kUnits[] = {"KB", "MB", "GB", "TB", "PB"};
  double value = static_cast<double>(bytes) / 1024;
  size_t unit = 0;
  while (value >= 1024 && unit + 1 < std::size(kUnits)) {
    value /= 1024;
    ++unit;
  }
  // One decimal below ten, as long as rounding does not make it ten.
  return locale.number(value, value < 9.95 ? 1 : 0) + " " + kUnits[unit];
}

std::string formatTime(uint64_t seconds, const locale::Locale &locale) {
  if (seconds == 0) {
    return {};
  }
  return locale.dateTime(static_cast<time_t>(seconds));
}

bool within(std::string_view path, std::string_view folder) {
  auto inner = normalize(path), outer = normalize(folder);
  auto parts = components(inner), leading = components(outer);
  if (leading.size() > parts.size()) {
    return false;
  }
  for (size_t i = 0; i < leading.size(); ++i) {
    if (!filesystem::sameName(parts[i], leading[i])) {
      return false;
    }
  }
  return true;
}

std::string pasteName(std::string_view name, bool folder, unsigned attempt) {
  if (attempt == 0) {
    return std::string(name);
  }
  auto dot = extensionAt(name, folder);
  auto stem = name.substr(0, dot), extension = name.substr(dot);
  auto copy = attempt == 1 ? std::string(" copy") : " copy " + std::to_string(attempt);
  return std::string(stem) + copy + std::string(extension);
}

std::vector<window::ClipboardItem> clipboardItems(const FileList &files) {
  std::string data = files.cut ? "cut" : "copy";
  std::string text;
  for (const auto &path : files.paths) {
    data += '\0';
    data += path;
    text += text.empty() ? path : "\n" + path;
  }
  if (data.size() + text.size() > window::kMaximumClipboardBytes) {
    return {{std::string(kClipboardFiles), std::move(data)}};
  }
  return {{std::string(kClipboardFiles), std::move(data)},
          {std::string(window::kClipboardText), std::move(text)}};
}

std::optional<FileList> parseClipboard(std::string_view data) {
  auto listed = window::parseClipboardFiles(data);
  if (!listed) {
    return {};
  }
  FileList result{listed->cut, {}};
  for (const auto &path : listed->paths) {
    if (path.starts_with('/')) {
      result.paths.push_back(normalize(path));
    }
  }
  if (result.paths.empty()) {
    return {};
  }
  return result;
}

std::vector<window::ClipboardItem> dragItems(const std::vector<std::string> &paths,
                                             size_t reserve) {
  auto items = clipboardItems({false, paths});
  constexpr char kHex[] = "0123456789ABCDEF";
  std::string uris;
  for (const auto &path : paths) {
    uris += "file://";
    for (unsigned char c : path) {
      bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
      if (plain || c == '/' || c == '-' || c == '.' || c == '_' || c == '~') {
        uris += static_cast<char>(c);
      } else {
        uris += '%';
        uris += kHex[c >> 4];
        uris += kHex[c & 15];
      }
    }
    uris += "\r\n";
  }
  items.insert(items.begin() + 1, {std::string(kUriList), std::move(uris)});
  // What does not fit goes, the plain text first and then the URIs.
  auto bytes = [&] {
    size_t total = reserve;
    for (const auto &item : items) {
      total += item.data.size();
    }
    return total;
  };
  while (items.size() > 1 && bytes() > window::kMaximumClipboardBytes) {
    items.pop_back();
  }
  return items;
}

std::vector<std::string> landed(const std::vector<std::string> &paths, std::string_view folder,
                                bool move) {
  std::vector<std::string> result;
  for (const auto &path : paths) {
    auto holder = parent(path);
    if (within(folder, path) || (move && within(holder, folder) && within(folder, holder))) {
      continue;
    }
    result.push_back(path);
  }
  return result;
}

std::optional<size_t> beside(size_t first, size_t last, size_t count,
                             const std::function<bool(size_t)> &stays) {
  for (auto row = last + 1; row < count; ++row) {
    if (stays(row)) {
      return row;
    }
  }
  for (auto row = first; row-- > 0;) {
    if (stays(row)) {
      return row;
    }
  }
  return std::nullopt;
}

bool Filter::matches(std::string_view file) const {
  if (foldersOnly) {
    return false;
  }
  if (extensions.empty()) {
    return true;
  }
  auto dot = file.rfind('.');
  if (dot == std::string_view::npos || dot == 0) {
    return false;
  }
  auto extension = file.substr(dot + 1);
  return std::any_of(extensions.begin(), extensions.end(), [&](const std::string &wanted) {
    return wanted.size() == extension.size() &&
           std::equal(wanted.begin(), wanted.end(), extension.begin(),
                      [](char a, char b) { return lower(a) == lower(b); });
  });
}

std::string Filter::label() const {
  if (extensions.empty()) {
    return name;
  }
  std::string result = name + " (";
  for (size_t i = 0; i < extensions.size(); ++i) {
    result += (i ? ", *." : "*.") + extensions[i];
  }
  return result + ")";
}

void History::visit(std::string path) {
  if (!paths_.empty() && paths_[at_] == path) {
    return;
  }
  if (!paths_.empty()) {
    paths_.resize(at_ + 1);
  }
  paths_.push_back(std::move(path));
  at_ = paths_.size() - 1;
}
std::string History::back() { return canBack() ? paths_[--at_] : current(); }
std::string History::forward() { return canForward() ? paths_[++at_] : current(); }
const std::string &History::current() const {
  static const std::string none;
  return paths_.empty() ? none : paths_[at_];
}

Browser::Browser(Options options) : options_(std::move(options)), columnWidth_(kColumnWidth) {
  panes_.push_back(std::make_unique<Pane>(std::string(), columnWidth_));
}

void Browser::go(std::string_view path, std::string fallback) {
  request(normalize(path, folder_.empty() ? "/" : folder_), {}, true);
  pendingFallback_ = std::move(fallback);
}
void Browser::back() {
  if (canBack()) {
    request(history_.back(), leaf(folder_), false);
  }
}
void Browser::forward() {
  if (canForward()) {
    request(history_.forward(), {}, false);
  }
}
void Browser::up() {
  if (canUp()) {
    ascend(parent(folder_), leaf(folder_));
  }
}
void Browser::ascend(const std::string &path, const std::string &child) {
  // Its column is there already, unless it could not be listed.
  if (auto listing = opened_.find(path); layout_ == View::Columns && listing != opened_.end() &&
                                         listing->second.entries && beneath(folder_, path)) {
    enter(lineage(path).size() - 1);
    face(panes_.size() - 1);
    return;
  }
  request(path, child, true);
}
void Browser::refresh() {
  refresh(folder_);
  // One listed at once may close another.
  for (const auto &path : opened()) {
    requestOpened(path);
  }
}
void Browser::reload() {
  refresh();
  seek();
}
void Browser::refresh(std::string_view folder) {
  if (folder.empty()) {
    return;
  }
  if (folder != folder_) {
    if (opened_.contains(folder)) {
      requestOpened(std::string(folder));
    }
    return;
  }
  // A listing under way is left to finish: a navigation is newer than the folder shown, and a
  // refresh may have read the folder before what changed, so it is followed by another. The listing
  // keeps the selection by path as it rebuilds the rows.
  if (pending_) {
    missed_ = true;
    return;
  }
  request(folder_, {}, false, true);
}

void Browser::viewAs(View view) {
  if (view == view_) {
    return;
  }
  auto before = selectedPathsShown();
  view_ = view;
  if (layOut() && selectedPathsShown() != before && options_.selected) {
    options_.selected();
  }
}

bool Browser::layOut() {
  auto layout = seeking() ? View::Details : view_;
  if (layout == layout_) {
    return false;
  }
  editing_.reset();
  auto paths = selectedPathsShown();
  auto current = selection() ? selection()->path : std::string();
  layout_ = layout;
  panes_.clear();
  current_ = 0;
  openedChanged_ = !std::exchange(opened_, {}).empty();
  line();
  load(current_);
  reselect(paths, current);
  arrange();
  face(panes_.size() - 1);
  if (std::exchange(openedChanged_, false) && options_.outlined) {
    options_.outlined();
  }
  return true;
}

void Browser::reselect(const std::vector<std::string> &paths, const std::string &current) {
  std::set<std::string_view> shown;
  for (const auto &item : pane().shown) {
    shown.insert(item.path);
  }
  auto nearest = [&](std::string path) {
    while (!shown.contains(path) && beneath(path, folder_)) {
      path = parent(path);
    }
    return path;
  };
  std::vector<std::string> keep;
  for (const auto &path : paths) {
    keep.push_back(nearest(path));
  }
  selectPaths(keep, nearest(current));
}

void Browser::columnWidth(float width) {
  columnWidth_ = std::clamp(width, kLeastColumn, kMostColumn);
  for (auto &pane : panes_) {
    pane->width.set(columnWidth_);
  }
}

void Browser::iconSize(float size) {
  iconSize_ = *std::ranges::min_element(kIconSizes, {},
                                        [size](float each) { return std::abs(each - size); });
}
bool Browser::resizeIcons(int steps) {
  auto at = std::ranges::find(kIconSizes, iconSize_) - kIconSizes.begin();
  auto next = std::clamp<std::ptrdiff_t>(at + steps, 0, std::ssize(kIconSizes) - 1);
  iconSize_ = kIconSizes[static_cast<size_t>(next)];
  return next != at;
}

std::vector<const Item *> Browser::inView(const Tree &tree) const {
  std::vector<const Item *> items;
  const auto *table = layout_ == View::Icons ? tree.find(keyboard()) : nullptr;
  if (!table) {
    return items;
  }
  const auto &shown = pane().shown;
  auto [first, last] = TableGeometry::of(*table).shown();
  for (auto index = first; index < std::min(last, shown.size()); ++index) {
    items.push_back(&shown[index]);
  }
  return items;
}

void Browser::disclose(std::string_view path, bool open) {
  if (layout_ != View::Details || seeking()) {
    return;
  }
  if (!open) {
    close(path);
    rebuild();
    if (options_.outlined) {
      options_.outlined();
    }
    return;
  }
  const auto &items = pane().shown;
  auto shown = std::ranges::find(items, path, &Item::path);
  if (!options_.outline || shown == items.end() || !shown->folder || shown->open) {
    return;
  }
  auto key = std::string(path);
  opened_[key];
  requestOpened(key);
  rebuild();
  if (options_.outlined) {
    options_.outlined();
  }
}

std::vector<std::string> Browser::opened() const {
  std::vector<std::string> result;
  for (const auto &[path, opened] : opened_) {
    result.push_back(path);
  }
  return result;
}

void Browser::requestOpened(const std::string &path) {
  auto found = opened_.find(path);
  if (found == opened_.end()) {
    return;
  }
  found->second.request = ++requests_;
  if (options_.load) {
    options_.load(path, found->second.request);
  }
}

// A listing for a folder opened in the outline: its contents, or, when it can no longer be
// listed, closing it, which the status line explains unless the folder is gone. Among columns it is
// shown as an empty one, which is explained for the folder selected.
void Browser::listedOpened(const std::string &path, Listing listing) {
  auto failure = unreadable(path);
  if (layout_ == View::Columns) {
    auto &opened = opened_[path];
    opened.request = 0;
    ++relisted_;
    bool selected = current_ + 1 < panes_.size() && panes_.back()->folder == path;
    if (listing.status == Listing::Status::Listed) {
      opened.entries = std::move(listing.entries);
      if (message_ == failure) {
        message_.clear();
      }
    } else {
      opened.entries.reset();
      if (selected && listing.status != Listing::Status::NotFound) {
        message_ = std::move(failure);
      }
    }
    for (auto &pane : panes_) {
      pane->filled = pane->filled && pane->folder != path;
    }
    arrange();
    return;
  }
  auto keep = selectedPathsShown();
  ++relisted_;
  if (listing.status == Listing::Status::Listed) {
    opened_[path].entries = std::move(listing.entries);
    if (message_ == failure) {
      message_.clear();
    }
  } else {
    if (listing.status != Listing::Status::NotFound) {
      message_ = std::move(failure);
    }
    close(path);
    if (options_.outlined) {
      options_.outlined();
    }
  }
  rebuild();
  if (selectedPathsShown() != keep && options_.selected) {
    options_.selected();
  }
}

// Hides a folder's contents, and those of every folder within it. What was selected among them is
// no longer, and when the keyboard was on one of them, it moves to the folder, which is selected.
void Browser::close(std::string_view path) {
  auto paths = selectedPathsShown();
  auto hidden = [&](const std::string &selected) { return beneath(selected, path); };
  if (std::any_of(paths.begin(), paths.end(), hidden)) {
    std::erase_if(paths, hidden);
    std::string current;
    if (const auto *selected = selection()) {
      current = selected->path;
    }
    if (current.empty() || beneath(current, path)) {
      current = std::string(path);
      if (std::find(paths.begin(), paths.end(), current) == paths.end()) {
        paths.push_back(current);
      }
    }
    selectPaths(paths, current);
    if (options_.selected) {
      options_.selected();
    }
  }
  for (auto next = opened_.begin(); next != opened_.end();) {
    next =
        next->first == path || beneath(next->first, path) ? opened_.erase(next) : std::next(next);
  }
}

void Browser::request(std::string path, std::string select, bool visit, bool refresh) {
  // A navigation that overtakes a refresh may yet leave the folder shown.
  missed_ = missed_ || (pending_ && pendingRefresh_);
  pending_ = ++requests_;
  pendingPath_ = std::move(path);
  pendingSelect_ = std::move(select);
  pendingFallback_.clear();
  pendingGone_ = false;
  pendingRefresh_ = refresh;
  pendingVisit_ = visit;
  if (visit) {
    editing_.reset();
  }
  if (options_.load) {
    options_.load(pendingPath_, pending_);
  }
}

void Browser::listed(uint64_t request, Listing listing) {
  if (request == completing_.request && request != 0) {
    completing_.request = 0;
    completing_.entries = std::move(listing.entries);
    return;
  }
  for (const auto &[path, opened] : opened_) {
    if (opened.request == request && request != 0) {
      auto folder = path;
      listedOpened(folder, std::move(listing));
      return;
    }
  }
  if (request != pending_ || pending_ == 0) {
    return;
  }
  pending_ = 0;
  switch (listing.status) {
  case Listing::Status::Listed:
    break;
  case Listing::Status::File:
    // A file is shown in its folder, selected.
    this->request(parent(pendingPath_), leaf(pendingPath_), pendingVisit_);
    return;
  case Listing::Status::NotFound:
  case Listing::Status::Failed:
    if (!pendingFallback_.empty()) {
      this->request(std::exchange(pendingFallback_, {}), {}, pendingVisit_);
      return;
    }
    // The folder shown was removed: show the nearest folder above it that is still there.
    if (listing.status == Listing::Status::NotFound && pendingPath_ != "/" &&
        (pendingPath_ == folder_ || pendingGone_)) {
      this->request(parent(pendingPath_), {}, true);
      pendingGone_ = true;
      return;
    }
    message_ = pendingPath_ + (listing.status == Listing::Status::NotFound ? " does not exist."
                                                                           : " could not be read.");
    if (std::exchange(missed_, false)) {
      refresh(folder_);
    }
    return;
  }
  const bool same = folder_ == pendingPath_;
  const bool refreshed = pendingRefresh_;
  ++relisted_;
  settle(pendingPath_, std::move(listing.entries));
  if (pendingVisit_) {
    history_.visit(folder_);
  }
  // What is being typed in the address bar is left alone when the folder shown is only listed
  // again, as it is whenever something in it changes.
  if (!refreshed) {
    message_.clear();
    arrived();
  }
  if (!same && options_.shown) {
    options_.shown(folder_);
  }
  if (!same && layout_ != View::Columns && std::exchange(openedChanged_, false) &&
      options_.outlined) {
    options_.outlined();
  }
  line();
  if (!same) {
    select(pane(), {}, std::nullopt);
  }
  load(current_);
  if (!pendingSelect_.empty() || !same) {
    select(pendingSelect_);
  }
  arrange();
  if (!refreshed) {
    face(panes_.size() - 1);
  }
  const bool missed = std::exchange(missed_, false);
  if (options_.selected) {
    options_.selected();
  }
  if (missed && same) {
    refresh(folder_);
  }
}

void Browser::settle(std::string folder, std::vector<Entry> entries) {
  if (folder != folder_) {
    // What is sought is sought in one folder, and the next is shown in the view chosen.
    forget();
    if (layout_ != view_) {
      layout_ = view_;
      panes_.resize(1);
      panes_.front()->filled = false;
      current_ = 0;
    }
    // Another folder shows none of the last one's opened, but may be a column beside it.
    if (layout_ == View::Columns) {
      if (!folder_.empty()) {
        opened_[folder_] = {0, std::move(entries_)};
      }
      opened_.erase(folder);
      openedChanged_ = true;
    } else if (!opened_.empty()) {
      opened_.clear();
      openedChanged_ = true;
    }
    folder_ = std::move(folder);
    revealing_.clear();
    revealed_.clear();
    room_.reset();
  }
  entries_ = std::move(entries);
}
void Browser::arrived() {
  address_.set(folder_);
  completing_ = {};
  ++arrivals_;
}

void Browser::showHidden(bool shown) {
  if (std::exchange(showHidden_, shown) != shown) {
    rebuild();
    seek();
  }
}
void Browser::filter(Filter filter) {
  filter_ = std::move(filter);
  rebuild();
  seek();
}
void Browser::sortBy(TableSort by) {
  sort_.set(std::move(by));
  arrangeFound();
  rebuild();
}
void Browser::sortOn(std::string_view column) {
  auto now = sort_.get();
  // As the headers have it, sizes and times start with the largest and the latest.
  bool numeric = column == kSize || column == kModified;
  sort_.set({std::string(column), now.column == column ? !now.descending : numeric});
  resorted();
}
void Browser::reverse() { sortOn(sort_.get().column); }
void Browser::resorted() {
  arrangeFound();
  rebuild();
  if (sort_.get().column != kFolder && options_.sorted) {
    options_.sorted();
  }
}
void Browser::arrangeFound() {
  auto by = sort_.get();
  if (by.column != kFolder) {
    lasting_ = by;
  }
  std::ranges::sort(found_, [&](const Item &left, const Item &right) {
    return foundBefore(left, right, by, options_.locale);
  });
}

void Browser::narrow() { ++asked_; }
void Browser::widen() {
  const bool sought = seeking();
  auto before = selectedPathsShown();
  auto current = selection() ? selection()->path : std::string();
  forget();
  if (!sought) {
    return;
  }
  // The table there is now takes the keyboard from the one that goes.
  ++arrivals_;
  if (!layOut()) {
    rebuild();
  }
  reselect(before, current);
  arrange();
  if (selectedPathsShown() != before && options_.selected) {
    options_.selected();
  }
}
void Browser::forget() {
  asked_ = 0;
  sought_.set({});
  contents_.set(false);
  found_.clear();
  holding_.clear();
  led_ = false;
  if (sort_.get().column == kFolder) {
    sort_.set(lasting_);
  }
  seek();
}
void Browser::contents(bool sought) {
  contents_.set(sought);
  seek();
}

void Browser::narrowed() {
  auto before = selectedPathsShown();
  // What was found goes on being shown, where it is still what is sought, until this search has
  // found something.
  std::erase_if(found_, [this](const Item &item) {
    return !seeking() || !filesystem::nameHolds(item.name, sought_.get());
  });
  holding_.clear();
  if (!layOut()) {
    rebuild();
  }
  lead();
  if (selectedPathsShown() != before && options_.selected) {
    options_.selected();
  }
  seek();
}
void Browser::lead() {
  if (!seeking()) {
    led_ = false;
  } else if (!pane().shown.empty() && (led_ || selectedItems().empty())) {
    select(pane(), {0}, 0);
    led_ = true;
  }
}

Query Browser::query(std::vector<std::string> paths) const {
  return {.folder = folder_,
          .paths = std::move(paths),
          .text = sought_.get(),
          .contents = contents_.get(),
          .hidden = showHidden_,
          .filter = filter_,
          .without = {}};
}
void Browser::seek() {
  if (!options_.search) {
    return;
  }
  if (!seeking() || folder_.empty()) {
    if (std::exchange(seeking_, {}).request) {
      options_.search(std::nullopt, 0);
    }
    return;
  }
  seeking_ = {.request = ++requests_, .asked = 1, .stale = true};
  options_.search(query({}), seeking_.request);
}

void Browser::found(uint64_t request, Found found) {
  if (request != seeking_.request || !seeking_.asked) {
    return;
  }
  seeking_.asked -= found.done ? 1 : 0;
  seeking_.cut = seeking_.cut || found.cut;
  seeking_.unread += found.unread;
  bool fresh = seeking_.stale && (found.done || !found.items.empty());
  if (found.items.empty() && !fresh) {
    return;
  }
  if (fresh) {
    found_.clear();
    holding_.clear();
    seeking_.stale = false;
  }
  if (seeking_.again) {
    std::set<std::string_view> anew;
    for (const auto &item : found.items) {
      anew.insert(item.path);
    }
    std::erase_if(found_, [&](const Item &item) { return anew.contains(item.path); });
  }

  // One in the folder shown is among its entries already.
  auto below = std::ranges::partition(
      found.items, [this](const Item &item) { return holder(item.path) != folder_; });
  for (const auto &item : below) {
    holding_.insert(item.name);
  }
  found.items.erase(below.begin(), below.end());
  auto before = [this, by = sort_.get()](const Item &left, const Item &right) {
    return foundBefore(left, right, by, options_.locale);
  };
  std::ranges::sort(found.items, before);
  auto had = static_cast<std::ptrdiff_t>(found_.size());
  std::ranges::move(found.items, std::back_inserter(found_));
  std::inplace_merge(found_.begin(), found_.begin() + had, found_.end(), before);

  auto selected = selectedPathsShown();
  rebuild();
  lead();
  if (selectedPathsShown() != selected && options_.selected) {
    options_.selected();
  }
}

void Browser::changed(const std::vector<std::string> &gone, std::vector<std::string> made) {
  if (!seeking()) {
    return;
  }
  std::set<std::string_view> left(gone.begin(), gone.end());
  for (const auto &path : gone) {
    if (holder(path) == folder_) {
      holding_.erase(leaf(path));
    }
  }
  if (std::erase_if(found_, [&](const Item &item) { return covered(left, item.path); })) {
    rebuild();
  }
  std::erase_if(made, [this](const std::string &path) { return !beneath(path, folder_); });
  if (!made.empty() && options_.search) {
    ++seeking_.asked;
    seeking_.again = true;
    options_.search(query(std::move(made)), seeking_.request);
  }
}

void Browser::locate(const std::string &path) {
  if (holder(path) != folder_) {
    request(parent(path), leaf(path), true);
    return;
  }
  widen();
  selectPath(path);
  arrange();
  if (options_.selected) {
    options_.selected();
  }
}

bool Browser::visible(const Entry &entry) const {
  return (showHidden_ || !entry.hidden()) && (entry.folder || filter_.matches(entry.name));
}
bool Browser::kept(const Entry &entry) const {
  return filesystem::nameHolds(entry.name, sought_.get()) || holding_.contains(entry.name);
}
void Browser::room(std::string_view folder, uint64_t bytes) {
  if (folder == folder_) {
    room_ = bytes;
  }
}

std::string Browser::expand(std::string_view typed) const {
  if (typed == "~" || typed.starts_with("~/")) {
    return options_.home + std::string(typed.substr(1));
  }
  return std::string(typed);
}

std::optional<Browser::Begun> Browser::begun() const {
  const auto &typed = address_.get();
  auto slash = typed.rfind('/');
  auto at = slash == std::string::npos ? 0 : slash + 1;
  auto name = typed.substr(at);
  if (typed == folder_ || typed.starts_with(' ') || name.empty() || name == "~" || name == "." ||
      name == "..") {
    return std::nullopt;
  }
  auto folder = at == 0 ? folder_ : normalize(expand(typed.substr(0, at)), folder_);
  return Begun{std::move(folder), std::move(name), at};
}

const std::vector<Entry> *Browser::entriesOf(const std::string &folder) const {
  if (folder == folder_) {
    return &entries_;
  }
  if (auto opened = opened_.find(folder); opened != opened_.end() && opened->second.entries) {
    return &*opened->second.entries;
  }
  return folder == completing_.folder ? &completing_.entries : nullptr;
}

void Browser::typing() {
  auto typed = begun();
  if (!typed || typed->folder.empty() || entriesOf(typed->folder)) {
    return;
  }
  completing_ = {typed->folder, ++requests_, {}};
  if (options_.load) {
    options_.load(typed->folder, completing_.request);
  }
}

// The first folder by name that begins with what is typed, or the one with that very name, spelled
// as it is and ready for the next.
Completion Browser::completion() const {
  auto typed = begun();
  const auto *entries = typed ? entriesOf(typed->folder) : nullptr;
  if (!entries) {
    return {};
  }
  const Entry *found = nullptr;
  for (const auto &entry : *entries) {
    if (!entry.folder || !filesystem::nameBegins(entry.name, typed->name) ||
        (entry.hidden() && !showHidden_ && !typed->name.starts_with('.'))) {
      continue;
    }
    if (!found || compareNames(entry.name, found->name, options_.locale) < 0) {
      found = &entry;
    }
  }
  if (!found) {
    return {};
  }
  size_t nameAt = 0;
  for (size_t at = 0; at < typed->name.size();) {
    (void)filesystem::nextFolded(typed->name, at);
    (void)filesystem::nextFolded(found->name, nameAt);
  }
  return {address_.get(), found->name.substr(nameAt) + "/",
          address_.get().substr(0, typed->at) + found->name + "/"};
}

void Browser::conventions(locale::Locale locale) {
  options_.locale = std::move(locale);
  arrangeFound();
  rebuild();
}

void Browser::rebuild() {
  for (auto &pane : panes_) {
    pane->filled = false;
  }
  load(current_);
  arrange();
}

// The entries to show in a pane, sorted, with each opened folder's contents beneath it, keeping the
// same entries selected.
void Browser::load(size_t index) {
  auto &pane = *panes_[index];
  pane.filled = true;
  if (index != current_) {
    pane.shown.clear();
    select(pane, {}, std::nullopt);
    auto listing = opened_.find(pane.folder);
    if (listing != opened_.end() && listing->second.entries) {
      add(pane, *listing->second.entries, pane.folder, 0);
    }
    followEdit();
    return;
  }
  const auto *selected = selection();
  auto current = selected ? selected->path : std::string();
  auto keep = selectedPathsShown();
  pane.shown.clear();
  add(pane, entries_, folder_, 0);
  std::ranges::copy_if(found_, std::back_inserter(pane.shown),
                       [this](const Item &item) { return visible(item); });
  if (!revealing_.empty() && !revealed_.empty() &&
      std::set<std::string>(keep.begin(), keep.end()) != revealed_) {
    // Something else was selected since.
    revealing_.clear();
    revealed_.clear();
  }
  if (!revealing_.empty()) {
    std::set<std::string_view> made(revealing_.begin(), revealing_.end());
    std::set<std::string> there;
    for (const auto &item : pane.shown) {
      if (made.contains(item.path)) {
        there.insert(item.path);
      }
    }
    if (!there.empty()) {
      keep = {there.begin(), there.end()};
      current = revealing_.front();
      led_ = false;
      revealed_ = std::move(there);
      if (revealed_.size() == made.size()) {
        revealing_.clear();
        revealed_.clear();
      }
    }
  }
  selectPaths(keep, current);
  followEdit();
}

// The pane for the folder shown, after one for each folder it is within among columns, where one
// already there for the same folder stays as it is.
void Browser::line() {
  auto folders = layout_ == View::Columns && !folder_.empty() ? lineage(folder_)
                                                              : std::vector<std::string>{folder_};
  current_ = folders.size() - 1;
  for (size_t index = 0; index < folders.size(); ++index) {
    if (index == panes_.size()) {
      panes_.push_back(std::make_unique<Pane>(folders[index], columnWidth_));
    } else if (layout_ != View::Columns) {
      panes_[index]->folder = folders[index];
    } else if (panes_[index]->folder != folders[index]) {
      panes_[index] = std::make_unique<Pane>(folders[index], panes_[index]->width.get());
    }
  }
}

// The columns after a change to the folder shown, its entries or its selection. The folder shown's
// is filled already, since which come after it depend on what is selected there.
void Browser::arrange() {
  if (layout_ != View::Columns || folder_.empty()) {
    return;
  }
  std::string next;
  if (auto items = selectedItems(); items.size() == 1 && items.front()->folder) {
    next = items.front()->path;
  }
  const auto last = current_ + 1;
  if (panes_.size() > last && panes_[last]->folder != next &&
      message_ == unreadable(panes_[last]->folder)) {
    message_.clear();
  }
  panes_.resize(std::min(panes_.size(), next.empty() ? last : last + 1));
  if (!next.empty()) {
    if (panes_.size() == last) {
      panes_.push_back(std::make_unique<Pane>(next, columnWidth_));
      face(last);
    } else if (panes_[last]->folder != next) {
      panes_[last] = std::make_unique<Pane>(next, panes_[last]->width.get());
      face(last);
    } else {
      select(*panes_[last], {}, std::nullopt);
    }
  }

  // Every folder but the one shown is listed as one opened in the outline is, once, and kept while
  // it has a column.
  std::set<std::string_view> folders;
  std::vector<std::string> unlisted;
  for (size_t index = 0; index < panes_.size(); ++index) {
    const auto &folder = panes_[index]->folder;
    if (index == current_) {
      continue;
    }
    folders.insert(folder);
    if (opened_.try_emplace(folder).second) {
      unlisted.push_back(folder);
      openedChanged_ = true;
    }
  }
  if (std::erase_if(opened_, [&](const auto &each) { return !folders.contains(each.first); })) {
    openedChanged_ = true;
  }

  for (size_t index = 0; index < panes_.size(); ++index) {
    if (!panes_[index]->filled) {
      load(index);
    }
    if (index >= current_) {
      continue;
    }
    // The next column's folder is what is selected in this one, spelled as it may be.
    const auto &shown = panes_[index]->shown;
    const auto &within = panes_[index + 1]->folder;
    auto row = std::ranges::find(shown, within, &Item::path);
    if (row == shown.end()) {
      row = std::ranges::find_if(shown, [name = leaf(within)](const Item &item) {
        return filesystem::sameName(item.name, name);
      });
    }
    if (row == shown.end()) {
      select(*panes_[index], {}, std::nullopt);
    } else {
      auto at = static_cast<size_t>(row - shown.begin());
      select(*panes_[index], {at}, at);
    }
  }
  if (std::exchange(openedChanged_, false) && options_.outlined) {
    options_.outlined();
  }
  // Listed last, since the owner may have a listing at once, which comes back here.
  for (const auto &folder : unlisted) {
    requestOpened(folder);
  }
}

// Goes to a column already listed at once, and to one that is not once it is. A listing on its way
// for the folder left, or for this one, is dropped: an owner following them lists both again.
void Browser::enter(size_t index) {
  if (index == current_ || index >= panes_.size()) {
    return;
  }
  auto path = panes_[index]->folder;
  auto listing = opened_.find(path);
  if (listing == opened_.end() || !listing->second.entries) {
    request(std::move(path), {}, true);
    return;
  }
  pending_ = 0;
  missed_ = false;
  message_.clear();
  auto entries = std::move(*listing->second.entries);
  settle(std::move(path), std::move(entries));
  history_.visit(folder_);
  arrived();
  if (options_.shown) {
    options_.shown(folder_);
  }
  line();
  arrange();
  if (options_.selected) {
    options_.selected();
  }
}
void Browser::onward() {
  auto next = current_ + 1;
  if (next >= panes_.size() || panes_[next]->shown.empty()) {
    return;
  }
  select(*panes_[next], {0}, 0);
  enter(next);
  face(panes_.size() - 1);
}
void Browser::chose(size_t index) {
  led_ = false;
  if (index != current_) {
    enter(index);
    return;
  }
  arrange();
  if (options_.selected) {
    options_.selected();
  }
}
void Browser::face(size_t index) {
  faced_ = index;
  ++faces_;
}

void Browser::edit(std::string path) {
  auto name = leaf(path);
  editing_ = std::unique_ptr<Editing>(new Editing{std::move(path), State(std::move(name))});
  message_.clear();
  followEdit();
}

void Browser::followEdit() {
  if (!editing_) {
    return;
  }
  bool shown = std::ranges::any_of(panes_, [this](const auto &pane) {
    return std::ranges::find(pane->shown, editing_->path, &Item::path) != pane->shown.end();
  });
  if (!shown && editing_->shown) {
    editing_.reset();
  } else {
    editing_->shown = shown;
  }
}

// Gives the owner what was typed, unless that changes nothing, and answers why it was refused.
std::string Browser::offerEdit() {
  auto typed = trimmed(editing_->name.get());
  return typed == leaf(editing_->path) || !options_.renamed
             ? std::string()
             : options_.renamed(editing_->path, typed);
}

void Browser::acceptEdit() {
  if (!editing_) {
    return;
  }
  auto why = offerEdit();
  if (why.empty()) {
    editing_.reset();
    return;
  }
  editing_->refused = editing_->name.get();
  editing_->why = std::move(why);
}

void Browser::finishEdit() {
  if (!editing_) {
    return;
  }
  auto why = trimmed(editing_->name.get()).empty() ? std::string() : offerEdit();
  editing_.reset();
  if (!why.empty()) {
    message_ = std::move(why);
  }
}

std::optional<TableEdit> Browser::editIn(const Pane &pane, const Lifetime &owner) {
  if (!editing_) {
    return std::nullopt;
  }
  auto item = std::ranges::find(pane.shown, editing_->path, &Item::path);
  if (item == pane.shown.end()) {
    return std::nullopt;
  }
  FieldOptions options{.compact = true};
  options.selected = {0, extensionAt(item->name, item->folder)};
  options.finished = {owner.token(), [this] { finishEdit(); }};
  TableEdit edit;
  edit.row = static_cast<size_t>(item - pane.shown.begin());
  edit.field = field("name", "Name", editing_->name.bind(), std::move(options));
  edit.field.action = {owner.token(), [this] { acceptEdit(); }};
  // What was refused is said until it is changed.
  edit.refused = editing_->name.get() == editing_->refused ? editing_->why : std::string();
  edit.canceled = {owner.token(), [this] { editing_.reset(); }};
  return edit;
}

void Browser::reveal(std::vector<std::string> paths) {
  auto before = selectedPathsShown();
  revealing_ = std::move(paths);
  revealed_.clear();
  rebuild();
  if (selectedPathsShown() != before && options_.selected) {
    options_.selected();
  }
}
void Browser::leave(const std::vector<std::string> &paths) {
  const auto &shown = pane().shown;
  std::set<std::string_view> named(paths.begin(), paths.end());
  // What is within a folder goes with it.
  std::vector<bool> leaving(shown.size());
  for (size_t row = 0; row < shown.size(); ++row) {
    leaving[row] = covered(named, shown[row].path);
  }

  auto rows = pane().selection.get();
  if (auto current = pane().selected.get()) {
    rows.insert(*current);
  }
  std::vector<std::string> left;
  std::optional<size_t> first, last;
  for (auto row : rows) {
    if (row >= shown.size()) {
      continue;
    }
    if (!leaving[row]) {
      left.push_back(shown[row].path);
      continue;
    }
    first = first.value_or(row);
    last = row;
  }
  if (!last) {
    return;
  }
  if (left.empty()) {
    auto stays = [&](size_t row) { return !leaving[row]; };
    if (auto next = beside(*first, *last, shown.size(), stays)) {
      left.push_back(shown[*next].path);
    }
  }
  led_ = false;
  const auto *current = selection();
  selectPaths(left, current ? current->path : std::string());
  arrange();
  if (options_.selected) {
    options_.selected();
  }
}
void Browser::add(Pane &pane, const std::vector<Entry> &entries, const std::string &folder,
                  unsigned depth) {
  const bool narrow = seeking();
  std::vector<Entry> listed;
  for (const auto &entry : entries) {
    if (visible(entry) && (!narrow || kept(entry))) {
      listed.push_back(entry);
    }
  }
  sort(listed, sort_.get(), options_.locale);
  for (auto &entry : listed) {
    auto path = join(folder, entry.name);
    auto opened =
        layout_ == View::Details && !narrow && entry.folder ? opened_.find(path) : opened_.end();
    bool open = opened != opened_.end();
    pane.shown.push_back({std::move(entry), path, depth, open});
    if (open && opened->second.entries) {
      add(pane, *opened->second.entries, path, depth + 1);
    }
  }
}

const Item *Browser::selection() const {
  auto index = pane().selected.get();
  return index && *index < pane().shown.size() ? &pane().shown[*index] : nullptr;
}
std::vector<const Item *> Browser::selectedItems() const {
  const auto &shown = pane().shown;
  auto rows = pane().selection.get();
  if (auto current = pane().selected.get()) {
    rows.insert(*current);
  }
  std::vector<const Item *> result;
  for (auto row : rows) {
    if (row < shown.size()) {
      result.push_back(&shown[row]);
    }
  }
  return result;
}
std::vector<std::string> Browser::selectedPathsShown() const {
  std::vector<std::string> result;
  for (const auto *item : selectedItems()) {
    result.push_back(item->path);
  }
  return result;
}
std::vector<std::string> Browser::selectedPaths() const {
  std::vector<std::string> result;
  auto selected = selectedItems();
  std::set<std::string_view> folders;
  for (const auto *item : selected) {
    if (item->folder) {
      folders.insert(item->path);
    }
  }
  for (const auto *item : selected) {
    if (item->path == "/" || !covered(folders, holder(item->path))) {
      result.push_back(item->path);
    }
  }
  return result;
}
void Browser::select(Pane &pane, std::set<size_t> rows, std::optional<size_t> keyboard) {
  pane.selected.set(keyboard);
  pane.selection.set(std::move(rows));
}
void Browser::select(std::string_view name) {
  const auto &shown = pane().shown;
  for (size_t i = 0; i < shown.size() && !name.empty(); ++i) {
    if (shown[i].name == name && holder(shown[i].path) == folder_) {
      select(pane(), {i}, i);
      return;
    }
  }
  select(pane(), {}, std::nullopt);
}
void Browser::selectPath(std::string_view path) { selectPaths({std::string(path)}, path); }
void Browser::selectPaths(const std::vector<std::string> &paths, std::string_view current) {
  const auto &shown = pane().shown;
  std::set<std::string_view> wanted(paths.begin(), paths.end());
  std::optional<size_t> keyboard;
  std::set<size_t> rows;
  for (size_t i = 0; i < shown.size(); ++i) {
    if (!wanted.contains(shown[i].path)) {
      continue;
    }
    if (shown[i].path == current) {
      keyboard = i;
    }
    rows.insert(i);
  }
  if (!keyboard && !rows.empty()) {
    keyboard = *rows.begin();
  }
  if (!options_.multiple && keyboard) {
    rows = {*keyboard};
  }
  select(pane(), std::move(rows), keyboard);
}
namespace {
// The entry with a name, spelled as given, or else ignoring case.
const Entry *named(const std::vector<Entry> &entries, std::string_view name) {
  const Entry *folded = nullptr;
  for (const auto &entry : entries) {
    if (entry.name == name) {
      return &entry;
    }
    if (!folded && filesystem::sameName(entry.name, name)) {
      folded = &entry;
    }
  }
  return folded;
}
} // namespace

const Entry *Browser::find(std::string_view name) const { return named(entries_, name); }
const Entry *Browser::find(std::string_view folder, std::string_view name) const {
  if (folder == folder_) {
    return find(name);
  }
  if (auto opened = opened_.find(folder); opened != opened_.end() && opened->second.entries) {
    return named(*opened->second.entries, name);
  }
  auto found = std::ranges::find_if(found_, [&](const Item &item) {
    return holder(item.path) == folder && filesystem::sameName(item.name, name);
  });
  return found == found_.end() ? nullptr : &*found;
}
bool Browser::lists(std::string_view folder) const {
  auto opened = opened_.find(folder);
  return folder == folder_ || (opened != opened_.end() && opened->second.entries);
}

std::string Browser::status() const {
  if (!activity_.empty()) {
    return activity_;
  }
  if (!message_.empty()) {
    return message_;
  }
  if (folder_.empty()) {
    return pending_ ? "Opening " + pendingPath_ + "..." : std::string();
  }
  auto count = pane().shown.size();
  auto result = std::string(seeking_.asked ? "Searching, " : "") + std::to_string(count) +
                (count == 1 ? " item" : " items");
  if (seeking_.cut) {
    result += ", more not shown";
  }
  uint64_t bytes = 0;
  bool files = false;
  auto selected = selectedItems();
  for (const auto *item : selected) {
    files = files || !item->folder;
    bytes += item->folder ? 0 : item->size;
  }
  if (files || selected.size() > 1) {
    result += ", " + std::to_string(selected.size()) + " selected";
  }
  if (files) {
    result += " (" + formatSize(bytes, options_.locale) + ")";
  }
  if (!showHidden_) {
    auto isHidden = [](const Entry &entry) { return entry.hidden(); };
    auto hidden = std::count_if(entries_.begin(), entries_.end(), isHidden);
    for (const auto &[path, opened] : opened_) {
      if (opened.entries && layout_ == View::Details && !seeking()) {
        hidden += std::count_if(opened.entries->begin(), opened.entries->end(), isHidden);
      }
    }
    if (hidden) {
      result += ", " + std::to_string(hidden) + " hidden";
    }
  }
  if (seeking_.unread) {
    result += ", " + std::to_string(seeking_.unread) + " could not be read";
  }
  if (room_) {
    result += ", " + formatSize(*room_, options_.locale) + " free";
  }
  return result;
}

void Browser::open() {
  if (auto selected = selectedItems(); selected.size() > 1 && options_.several) {
    std::vector<Item> items;
    for (const auto *item : selected) {
      items.push_back(*item);
    }
    options_.several(std::move(items));
    return;
  }
  if (const auto *selected = selection()) {
    openEntry(*selected);
  }
}
void Browser::openEntry(const Item &item) {
  if (item.folder) {
    // Among columns, the folder selected has the next one.
    if (current_ + 1 < panes_.size() && panes_[current_ + 1]->folder == item.path) {
      enter(current_ + 1);
      return;
    }
    request(item.path, {}, true);
    return;
  }
  auto opened = options_.opened;
  auto copy = item;
  if (opened) {
    opened(copy);
  }
}

Element Browser::toolbar(std::string key, const Lifetime &owner) {
  Crumbs crumbs{.after = keyboard(),
                .edition = arrivals_,
                .completion = completion(),
                .changed = {owner.token(), [this] { typing(); }}};
  auto folders = folder_.empty() ? std::vector<std::string>{} : lineage(folder_);
  for (size_t index = 0; index < folders.size(); ++index) {
    const auto &folder = folders[index];
    auto child = index + 1 < folders.size() ? leaf(folders[index + 1]) : std::string();
    crumbs.parts.push_back({index ? leaf(folder) : folder,
                            {owner.token(), [this, folder, child] { ascend(folder, child); }}});
    if (options_.aside) {
      crumbs.parts.back().aside = {owner.token(), [this, folder] { options_.aside(folder); }};
    }
  }
  auto address = pathField("address", "Address", address_.bind(), std::move(crumbs),
                           {owner.token(), [this] { address_.set(folder_); }});
  address.action = {owner.token(), [this] { go(expand(trimmed(address_.get()))); }};
  address.width = fill();
  auto back = icon("back", Icon::Back, "Back", {owner.token(), [this] { this->back(); }});
  back.enabled = canBack();
  back.tooltip = "Back";
  auto forward =
      icon("forward", Icon::Forward, "Forward", {owner.token(), [this] { this->forward(); }});
  forward.enabled = canForward();
  forward.tooltip = "Forward";
  auto up = icon("up", Icon::Up, "Up", {owner.token(), [this] { this->up(); }});
  up.enabled = canUp();
  up.tooltip = "Up one level";
  std::vector<Element> parts{std::move(back), std::move(forward), std::move(up),
                             std::move(address)};
  if (narrowing()) {
    auto sought = field(
        std::string(kSearch), "Search", sought_.bind(),
        {.compact = true, .changed = {owner.token(), [this] { narrowed(); }}, .asked = asked_});
    sought.action = {owner.token(), [this] { open(); }};
    sought.width = fixed(kSearchWidth);
    parts.push_back(std::move(sought));
    if (options_.search) {
      auto contents =
          checkbox("contents", "Contents", contents_.bind(), {owner.token(), [this] { seek(); }});
      contents.tooltip = "Also look inside text files";
      parts.push_back(std::move(contents));
    }
  }
  if (options_.views) {
    // While something is sought, only details have room for where it was found.
    auto view = [&](const char *key, Icon glyph, const char *name, View as) {
      auto button = latch(key, glyph, name, layout_ == as, {owner.token(), [this, as] {
                                                              viewAs(as);
                                                              if (options_.viewed) {
                                                                options_.viewed();
                                                              }
                                                            }});
      button.tooltip = name;
      button.enabled = !seeking();
      parts.push_back(std::move(button));
    };
    view("view-icons", Icon::ViewIcons, "Icons", View::Icons);
    view("view-details", Icon::ViewDetails, "Details", View::Details);
    view("view-columns", Icon::ViewColumns, "Columns", View::Columns);
  }
  return row(std::move(key), std::move(parts));
}

Browser::Landing Browser::landing(std::optional<size_t> row) const { return landing(pane(), row); }
Browser::Landing Browser::landing(const Pane &pane, std::optional<size_t> row) const {
  const auto &shown = pane.shown;
  if (!row || *row >= shown.size()) {
    return {pane.folder, std::nullopt};
  }
  const auto &item = shown[*row];
  if (item.folder) {
    return {item.path, row};
  }
  // A file opened beneath a folder in the outline is in that folder, which is the row above it one
  // level out.
  for (auto above = *row; item.depth > 0 && above-- > 0;) {
    if (shown[above].depth < item.depth) {
      return {shown[above].path, above};
    }
  }
  return {parent(item.path), std::nullopt};
}

TableDrop Browser::dropping(std::optional<size_t> row, const DragOffer &offer) const {
  return dropping(pane(), row, offer);
}
TableDrop Browser::dropping(const Pane &pane, std::optional<size_t> row,
                            const DragOffer &offer) const {
  if (!options_.dropped || !offer.holds(kClipboardFiles)) {
    return {};
  }
  auto action = (offer.actions & window::kDragMove)   ? window::kDragMove
                : (offer.actions & window::kDragCopy) ? window::kDragCopy
                                                      : window::kDragNone;
  if (action == window::kDragNone) {
    return {};
  }
  auto where = landing(pane, row);
  // What was found is in many folders, so only one of them takes anything.
  if (seeking() && !where.row) {
    return {};
  }
  // A drag from this window shows what it carries, so a drop that would change nothing is refused
  // while it is held there.
  if (offer.own) {
    for (const auto &item : *offer.own) {
      if (item.format != kClipboardFiles) {
        continue;
      }
      auto files = parseClipboard(item.data);
      if (files && landed(files->paths, where.folder, action == window::kDragMove).empty()) {
        return {};
      }
    }
  }
  return {action, where.row};
}

void Browser::drop(std::optional<size_t> row, uint8_t action,
                   std::vector<window::ClipboardItem> items) {
  drop(pane(), row, action, std::move(items));
}
void Browser::drop(const Pane &pane, std::optional<size_t> row, uint8_t action,
                   std::vector<window::ClipboardItem> items) {
  if (!options_.dropped || (action != window::kDragMove && action != window::kDragCopy)) {
    return;
  }
  for (const auto &item : items) {
    if (item.format != kClipboardFiles) {
      continue;
    }
    auto files = parseClipboard(item.data);
    if (!files) {
      return;
    }
    auto where = landing(pane, row);
    if (seeking() && !where.row) {
      return;
    }
    files->cut = action == window::kDragMove;
    files->paths = landed(files->paths, where.folder, files->cut);
    if (!files->paths.empty()) {
      options_.dropped(std::move(*files), std::move(where.folder));
    }
    return;
  }
}

Icon Browser::iconOf(const Item &item) const {
  auto chosen = options_.icon ? options_.icon(item) : Icon::None;
  if (chosen != Icon::None) {
    return chosen;
  }
  return item.folder ? Icon::Folder : Icon::File;
}

// What dragging a row of the folder shown carries.
std::optional<DragOut> Browser::dragged(size_t index) {
  const auto &shown = pane().shown;
  if (index >= shown.size()) {
    return std::nullopt;
  }
  // A row among several selected carries them all, and one carried alone, the folder it may be
  // within, draws its own picture and name.
  const auto *item = &shown[index];
  auto paths = std::vector<std::string>{item->path};
  if (auto selected = selectedItems();
      selected.size() > 1 && std::ranges::find(selected, item) != selected.end()) {
    paths = selectedPaths();
    if (paths.size() == 1) {
      item = *std::ranges::find_if(
          selected, [&](const Item *chosen) { return chosen->path == paths.front(); });
    }
  }
  // Handed to the program it is dropped on, to change as far as this program may, unless there are
  // more than a drag hands over.
  std::vector<window::DragFile> files;
  size_t reserve = 0;
  if (paths.size() <= window::kMaximumDragFiles) {
    for (const auto &path : paths) {
      files.push_back({path, true});
      reserve += path.size();
    }
  }
  auto items = dragItems(paths, reserve);
  size_t bytes = reserve;
  for (const auto &carried : items) {
    bytes += carried.data.size();
  }
  if (bytes > window::kMaximumClipboardBytes) {
    message_ = "Too many items are selected to drag at once.";
    return std::nullopt;
  }
  auto label = paths.size() == 1 ? item->name : std::to_string(paths.size()) + " items";
  DragOut out{std::move(items), window::kDragCopy | window::kDragMove | window::kDragLink,
              iconOf(*item), std::move(label)};
  out.files = std::move(files);
  return out;
}

// One pane's table. Its callbacks find the pane again, which may have gone by the time they run.
Element Browser::paneTable(std::string key, size_t index, const Lifetime &owner) {
  const auto &pane = *panes_[index];
  const bool details = layout_ == View::Details, columns = layout_ == View::Columns;
  const bool narrow = seeking();
  Table table;
  table.columns = {{std::string(kName), "Name", fill().atLeast(columns ? 0 : kLeastName)}};
  if (details) {
    table.columns.insert(table.columns.end(),
                         {{std::string(kSize), "Size", fixed(80), true, true},
                          {std::string(kType), "Type", fixed(140)},
                          {std::string(kModified), "Modified", fixed(150), false, true}});
    if (narrow) {
      table.columns.insert(table.columns.begin() + 1,
                           {std::string(kFolder), "Folder", fill().atLeast(kLeastFolder)});
    }
    table.sort = sort_.bind();
    table.widths = widths_.bind();
    table.outline = options_.outline && !narrow;
  }
  table.header = details;
  table.tiles = layout_ == View::Icons;
  table.tilePicture = iconSize_;
  auto at = [this, index]() -> const Pane * {
    return index < panes_.size() ? panes_[index].get() : nullptr;
  };
  table.count = pane.shown.size();
  table.row = [this, at, narrow](size_t row) {
    const auto *pane = at();
    if (!pane || row >= pane->shown.size()) {
      return TableRow{};
    }
    const auto &item = pane->shown[row];
    TableRow result;
    result.icon = iconOf(item);
    if (layout_ == View::Icons && options_.thumbnail) {
      result.thumbnail = options_.thumbnail(item);
    }
    result.cells = {item.name};
    result.dimmed = dimmed_.contains(item.path);
    result.identity = item.path;
    result.leads = layout_ == View::Columns && item.folder;
    if (layout_ == View::Details) {
      if (narrow) {
        auto within = holder(item.path);
        result.cells.emplace_back(beneath(within, folder_)
                                      ? within.substr(folder_ == "/" ? 1 : folder_.size() + 1)
                                      : std::string_view());
      }
      result.cells.insert(result.cells.end(),
                          {item.folder ? std::string() : formatSize(item.size, options_.locale),
                           item.type, formatTime(item.modified, options_.locale)});
      result.depth = item.depth;
      result.disclosure = !options_.outline || narrow || !item.folder ? Disclosure::None
                          : item.open                                 ? Disclosure::Open
                                                                      : Disclosure::Closed;
    }
    return result;
  };
  table.selected = pane.selected.bind();
  if (options_.multiple) {
    table.selection = pane.selection.bind();
  }
  table.contents = narrow ? "found in " + pane.folder : pane.folder;
  table.deleted = relisted_;
  table.edit = editIn(pane, owner);
  table.disclose = [this, at](size_t row, bool open) {
    if (const auto *pane = at(); pane && row < pane->shown.size()) {
      auto path = pane->shown[row].path;
      disclose(path, open);
    }
  };
  if (options_.menu) {
    table.menu = [this](std::optional<size_t>) { return options_.menu(); };
  }
  if (options_.aside) {
    table.aside = [this, at](size_t row) {
      if (const auto *pane = at(); pane && row < pane->shown.size() && pane->shown[row].folder) {
        auto path = pane->shown[row].path;
        options_.aside(path);
      }
    };
  }
  if (options_.drag) {
    // Only from the folder shown, which a press on a column has made its.
    table.drag = [this, index](size_t row) {
      return index == current_ ? dragged(row) : std::nullopt;
    };
  }
  if (options_.dropped) {
    table.dropping = [this, at](const TableSpot &spot, const DragOffer &offer) {
      const auto *pane = at();
      return pane ? dropping(*pane, spot.row, offer) : TableDrop{};
    };
    table.dropped = [this, at](const TableSpot &spot, uint8_t action,
                               std::vector<window::ClipboardItem> items) {
      if (const auto *pane = at()) {
        drop(*pane, spot.row, action, std::move(items));
      }
    };
  }
  table.resized = {owner.token(), [this] {
                     if (options_.resized) {
                       options_.resized();
                     }
                   }};
  table.selectionChanged = {owner.token(), [this, index] { chose(index); }};
  table.sorted = {owner.token(), [this] { resorted(); }};
  if (columns) {
    table.pressed = {owner.token(), [this, index] { enter(index); }};
    table.tabStop = std::to_string(current_);
  }
  auto result = ui::table(std::move(key), std::move(table), {owner.token(), [this] { open(); }});
  result.label = !columns ? "Files" : pane.folder == "/" ? "/" : leaf(pane.folder);
  result.height = fill();
  return result;
}

std::string Browser::keyboard() const {
  auto result = std::string(kEntries);
  return layout_ == View::Columns ? result + "/" + std::to_string(current_) : result;
}

Element Browser::entries(const Lifetime &owner) {
  if (layout_ != View::Columns) {
    return paneTable(std::string(kEntries), current_, owner);
  }
  std::vector<Element> parts;
  for (size_t index = 0; index < panes_.size(); ++index) {
    auto &width = panes_[index]->width;
    auto table = paneTable(std::to_string(index), index, owner);
    table.width = fixed(width.get());
    parts.push_back(std::move(table));
    parts.push_back(splitter("split-" + std::to_string(index), "Column width", width.bind(),
                             {.least = kLeastColumn, .most = kMostColumn},
                             {owner.token(), [this, index] {
                                if (index < panes_.size()) {
                                  columnWidth_ = panes_[index]->width.get();
                                }
                                if (options_.resized) {
                                  options_.resized();
                                }
                              }}));
  }
  auto result = columns(std::string(kEntries), std::move(parts),
                        {.current = std::to_string(current_),
                         .shown = std::to_string(std::min(faced_, panes_.size() - 1)),
                         .asked = faces_,
                         .left = {owner.token(), [this] { up(); }},
                         .right = {owner.token(), [this] { onward(); }}});
  result.label = "Files";
  result.height = fill();
  return result;
}

Element Browser::view(std::string key, const Lifetime &owner) {
  auto files = entries(owner);
  auto across = options_.beside ? options_.beside() : std::vector<Element>{};
  if (!across.empty()) {
    files.width = fill();
    across.push_back(std::move(files));
    files = row("body", std::move(across), {.gap = 0});
    files.height = fill();
  }
  std::vector<Element> parts{toolbar("toolbar", owner), std::move(files)};
  if (auto notice = options_.notice ? options_.notice() : std::nullopt) {
    parts.push_back(std::move(*notice));
  }
  parts.push_back(label("status", status(), LabelStyle::Secondary));
  return column(std::move(key), std::move(parts));
}

FileDialog::FileDialog(Options options)
    : options_(std::move(options)),
      browser_({.load = options_.load,
                .search = options_.search,
                .opened = [this](const Item &item) { choose(item); },
                .selected =
                    [this] {
                      // A file selected names what the dialog would choose, as in Windows, and in
                      // a Choose Folder dialog a folder does.
                      if (const auto *meant = selected();
                          meant && (meant->folder == (request_.mode == Mode::Folder))) {
                        name_.set(meant->name);
                      }
                      preview_.follow(browser_.selection());
                    },
                .shown =
                    [this](const std::string &folder) {
                      // A Choose Folder dialog chooses the folder shown until one in it is named.
                      if (request_.mode == Mode::Folder) {
                        name_.set({});
                      }
                      if (folderShown) {
                        folderShown(folder);
                      }
                    },
                .outline = true,
                .multiple = true,
                .outlined = options_.outlined,
                .menu = [this] { return contextMenu(); },
                .resized = options_.resized,
                .drag = options_.drag,
                .dropped = options_.dropped,
                .renamed = options_.renamed}),
      preview_(options_.preview) {}

void FileDialog::show(Request request) {
  request_ = std::move(request);
  shown_ = true;
  message_.clear();
  confirming_.clear();
  filters_ = request_.filters;
  if (request_.mode == Mode::Folder) {
    filters_ = {{"Folders", {}, true}};
  } else {
    filters_.push_back({"All files", {}});
  }
  type_.set(filters_.front().label());
  // Each request starts with the folder's contents alone and nothing selected, whichever folder it
  // shows.
  browser_.widen();
  browser_.filter(filters_.front());
  while (!browser_.opened().empty()) {
    browser_.disclose(browser_.opened().front(), false);
  }
  browser_.selectPaths({});
  name_.set(request_.mode == Mode::Save ? request_.name : std::string());
  // The folder it showed last time is listed again only if the request names it, so it is heard
  // now; another folder is heard when its listing arrives.
  if (folderShown && !browser_.folder().empty()) {
    folderShown(browser_.folder());
  }
  browser_.go(request_.path.empty() ? options_.home : request_.path, options_.home);
}

void FileDialog::cancel() {
  if (!std::exchange(shown_, false)) {
    return;
  }
  confirming_.clear();
  preview_.close();
  if (closed) {
    closed();
  }
  auto canceled = request_.canceled;
  if (canceled) {
    canceled();
  }
}

void FileDialog::finish(std::string path) {
  shown_ = false;
  confirming_.clear();
  preview_.close();
  if (closed) {
    closed();
  }
  auto chosen = request_.chosen;
  if (chosen) {
    chosen(std::move(path));
  }
}

void FileDialog::filterChanged() {
  for (const auto &filter : filters_) {
    if (filter.label() == type_.get()) {
      browser_.filter(filter);
    }
  }
}

const Item *FileDialog::selected() const {
  return request_.mode == Mode::Save && browser_.leading() ? nullptr : browser_.selection();
}

std::string FileDialog::where() const {
  const auto *meant = selected();
  return meant ? parent(meant->path) : browser_.folder();
}

void FileDialog::accept() {
  message_.clear();
  auto typed = trimmed(name_.get());
  if (request_.mode == Mode::Folder) {
    acceptFolder(where(), typed);
    return;
  }
  if (typed.empty()) {
    // With no name, Open opens a selected folder.
    if (const auto *selected = browser_.selection(); selected && selected->folder) {
      browser_.open();
    } else {
      message_ = request_.mode == Mode::Save ? "Type a name to save as." : "Choose a file.";
    }
    return;
  }
  acceptIn(where(), typed);
}

void FileDialog::choose(const Item &item) {
  message_.clear();
  name_.set(item.name);
  if (request_.mode == Mode::Folder) {
    acceptFolder(parent(item.path), item.name);
  } else {
    acceptIn(parent(item.path), item.name);
  }
}

void FileDialog::acceptIn(const std::string &folder, const std::string &typed) {
  if (browser_.folder().empty()) {
    message_ = "No folder is shown.";
    return;
  }
  // A name there spelled otherwise, which volumes take as the same, is the one chosen.
  const auto *entry = browser_.find(folder, typed);
  // A path goes to its folder: for Open, a file there is selected; for Save, its name is kept. So
  // does a name that may or may not be in a folder only what a search found is known of.
  if (typed.find('/') != std::string::npos || (!entry && !browser_.lists(folder))) {
    auto path = normalize(typed, folder);
    if (request_.mode == Mode::Save && !typed.ends_with('/') && path != "/") {
      name_.set(leaf(path));
      browser_.go(parent(path));
    } else {
      name_.set({});
      browser_.go(path);
    }
    return;
  }
  auto path = join(folder, entry ? entry->name : typed);
  if (entry && entry->folder) {
    name_.set({});
    browser_.go(path);
    return;
  }
  if (request_.mode == Mode::Open) {
    if (!entry) {
      message_ = typed + " is not in " +
                 (folder == browser_.folder() ? std::string("this folder") : leaf(folder)) + ".";
      return;
    }
    finish(path);
    return;
  }
  confirm(path, entry != nullptr);
}

void FileDialog::acceptFolder(const std::string &folder, const std::string &typed) {
  const auto &shown = browser_.folder();
  if (shown.empty()) {
    message_ = "No folder is shown.";
    return;
  }
  // A path goes to that folder, to be chosen there.
  if (typed.find('/') != std::string::npos) {
    name_.set({});
    browser_.go(normalize(typed, folder));
    return;
  }
  if (typed.empty()) {
    confirm(shown, false);
    return;
  }
  const auto *entry = browser_.find(folder, typed);
  if (!entry && !browser_.lists(folder)) {
    name_.set({});
    browser_.go(join(folder, typed));
    return;
  }
  if (!entry || !entry->folder) {
    message_ = typed + " is not a folder here.";
    return;
  }
  confirm(join(folder, entry->name), false);
}

void FileDialog::confirm(const std::string &path, bool replacing) {
  auto check = request_.check ? request_.check(path) : Check{};
  if (!check.refused.empty()) {
    message_ = std::move(check.refused);
    return;
  }
  if (replacing || !check.caution.empty()) {
    confirming_ = path;
    replacing_ = replacing;
    caution_ = std::move(check.caution);
    return;
  }
  finish(path);
}

void FileDialog::replace() {
  if (!confirming_.empty()) {
    finish(confirming_);
  }
}

std::string FileDialog::title() const {
  if (!request_.title.empty()) {
    return request_.title;
  }
  return request_.mode == Mode::Save     ? "Save As"
         : request_.mode == Mode::Folder ? "Choose Folder"
                                         : "Open";
}

Element FileDialog::view() {
  bool save = request_.mode == Mode::Save;
  bool folders = request_.mode == Mode::Folder;
  std::vector<std::string> types;
  for (const auto &filter : filters_) {
    types.push_back(filter.label());
  }
  auto name = field("name", "", name_.bind(), {.compact = true});
  auto status =
      label("message", message_.empty() ? browser_.status() : message_, LabelStyle::Secondary);
  status.width = fill();
  std::vector<Element> names{labelled(
      "name-row", label("name-label", folders ? "Folder:" : "File name:"), {std::move(name)})};
  if (!folders) {
    names.push_back(labelled("type-row", label("type-label", "Files of type:"),
                             {comboBox("type", std::move(types), type_.bind(),
                                       {lifetime_.token(), [this] { filterChanged(); }})}));
  }
  std::vector<Element> parts{browser_.toolbar("toolbar", lifetime_), browser_.entries(lifetime_)};
  if (auto notice = options_.notice ? options_.notice() : std::nullopt) {
    parts.push_back(std::move(*notice));
  }
  parts.push_back(grid("names", std::move(names)));
  if (!request_.note.empty()) {
    parts.push_back(paragraph("note", request_.note));
  }
  parts.push_back(
      row("buttons",
          {std::move(status),
           defaultButton("accept",
                         save      ? "Save"
                         : folders ? "Choose"
                                   : "Open",
                         {lifetime_.token(), [this] { accept(); }}, !browser_.folder().empty()),
           button("cancel", "Cancel", {lifetime_.token(), [this] { cancel(); }})}));
  auto result = column("dialog", std::move(parts));
  if (!confirming_.empty()) {
    std::string asked = replacing_ ? leaf(confirming_) + " already exists. " : std::string();
    if (!caution_.empty()) {
      asked += caution_ + " ";
    }
    asked += replacing_ ? "Replace it?" : folders ? "Choose it?" : "Save it?";
    auto cancel = Action{lifetime_.token(), [this] { confirming_.clear(); }};
    auto accept = replacing_ ? "Replace" : folders ? "Choose" : "Save";
    result.popups.push_back(
        question("replace", folders ? "Confirm Choose Folder" : "Confirm Save As",
                 {paragraph("question", std::move(asked))},
                 {defaultButton("replace", accept, {lifetime_.token(), [this] { replace(); }}),
                  button("keep", "Cancel", cancel)},
                 cancel));
  }
  if (preview_.ready()) {
    result.popups.push_back(preview_.popup(lifetime_));
  }
  if (options_.popups) {
    std::ranges::move(options_.popups(), std::back_inserter(result.popups));
  }
  return result;
}

// Opening the selected entry, a folder to show it and a file to choose it, as double-clicking it
// does, and choosing a folder in a Choose Folder dialog; previewing it; and what the owner adds.
// With several selected, only previewing the one pressed and the owner's items.
std::vector<Element> FileDialog::contextMenu() {
  const auto *item = browser_.selection();
  bool many = browser_.selectedItems().size() > 1;
  bool folders = request_.mode == Mode::Folder;
  std::vector<Element> items;
  if (item && !many) {
    if (item->folder) {
      items.push_back(menuItem(
          "open", "Open", {lifetime_.token(), [this, path = item->path] { browser_.go(path); }},
          true, MenuMark::None, "Enter"));
    }
    if (item->folder == folders) {
      items.push_back(menuItem("choose",
                               folders                       ? "Choose"
                               : request_.mode == Mode::Save ? "Save"
                                                             : "Open",
                               {lifetime_.token(), [this, chosen = *item] { choose(chosen); }},
                               true, MenuMark::None, folders ? "" : "Enter"));
    }
    if (browser_.seeking()) {
      items.push_back(
          menuItem("locate", "Show in Folder",
                   {lifetime_.token(), [this, path = item->path] { browser_.locate(path); }}, true,
                   MenuMark::None, std::string(kLocateKeys)));
    }
  }
  if (item) {
    items.push_back(menuItem("preview", "Preview",
                             {lifetime_.token(), [this] { preview_.show(browser_.selection()); }},
                             true, MenuMark::None, preview_.command(browser_, true).chord.text()));
  }
  auto owned = options_.menu ? options_.menu() : std::vector<Element>{};
  if (item && !owned.empty()) {
    items.push_back(separator("opening"));
  }
  std::ranges::move(owned, std::back_inserter(items));
  return items;
}

Popup FileDialog::popup() {
  auto result =
      dialog(kPopup, title(), view(), kWidth, kHeight, {lifetime_.token(), [this] { cancel(); }});
  result.escape = true;
  result.focusOn = request_.mode == Mode::Save ? "name" : browser_.keyboard();
  result.intercept = intercept;
  return result;
}
} // namespace desktop::ui::files
