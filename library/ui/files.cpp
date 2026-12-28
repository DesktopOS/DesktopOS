#include <algorithm>
#include <cctype>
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

char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

// Orders names by the locale's collation, digits by value, then by their bytes where the collation
// finds them equal, so the order is total and the same every time.
int compareNames(std::string_view left, std::string_view right, const locale::Locale &locale) {
  if (auto order = locale.compare(left, right, true)) {
    return order;
  }
  return left.compare(right) < 0 ? -1 : (left == right ? 0 : 1);
}

std::string trimmed(std::string_view text) {
  auto first = text.find_first_not_of(' ');
  if (first == std::string_view::npos) {
    return {};
  }
  return std::string(text.substr(first, text.find_last_not_of(' ') - first + 1));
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

// Whether a path is within a folder by the plain spelling of both, as the paths a browser keeps
// for its outline are spelled the same way.
bool beneath(std::string_view path, std::string_view folder) {
  return path.size() > folder.size() && path.starts_with(folder) &&
         (folder == "/" || path[folder.size()] == '/');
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

void sort(std::vector<Entry> &entries, const TableSort &by, const locale::Locale &locale) {
  auto column = std::string_view(by.column);
  std::stable_sort(entries.begin(), entries.end(), [&](const Entry &left, const Entry &right) {
    if (left.folder != right.folder) {
      return left.folder;
    }
    int order = 0;
    if (column == kSize && left.size != right.size) {
      order = left.size < right.size ? -1 : 1;
    } else if (column == kModified && left.modified != right.modified) {
      order = left.modified < right.modified ? -1 : 1;
    } else if (column == kType) {
      order = compareNames(left.type, right.type, locale);
    }
    if (order == 0) {
      order = compareNames(left.name, right.name, locale);
    }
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
  auto dot = folder ? std::string_view::npos : name.rfind('.');
  if (dot == 0) {
    dot = std::string_view::npos;
  }
  auto stem = name.substr(0, dot);
  auto extension = dot == std::string_view::npos ? std::string_view() : name.substr(dot);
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

namespace {
// Of files dropped into a folder, those that a drop would change: a folder is not put into itself
// or a folder within it, and a move leaves those already in the folder where they are.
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
} // namespace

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

Browser::Browser(Options options) : options_(std::move(options)) {}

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
    request(parent(folder_), leaf(folder_), true);
  }
}
void Browser::refresh() {
  refresh(folder_);
  for (const auto &[path, opened] : opened_) {
    requestOpened(path);
  }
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
  // A navigation under way is newer than the folder shown, so it is left to finish. The listing
  // keeps the selection by path as it rebuilds the rows.
  if (!pending_) {
    request(folder_, {}, false);
    pendingRefresh_ = true;
  }
}

void Browser::disclose(std::string_view path, bool open) {
  if (!open) {
    close(path);
    rebuild();
    if (options_.outlined) {
      options_.outlined();
    }
    return;
  }
  auto shown = std::find_if(shown_.begin(), shown_.end(),
                            [&](const Item &item) { return item.path == path; });
  if (!options_.outline || shown == shown_.end() || !shown->folder || shown->open) {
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
// listed, closing it, which the status line explains unless the folder is gone.
void Browser::listedOpened(const std::string &path, Listing listing) {
  auto keep = selectedPathsShown();
  auto unreadable = path + " could not be read.";
  if (listing.status == Listing::Status::Listed) {
    opened_[path].entries = std::move(listing.entries);
    if (message_ == unreadable) {
      message_.clear();
    }
  } else {
    if (listing.status != Listing::Status::NotFound) {
      message_ = std::move(unreadable);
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

void Browser::request(std::string path, std::string select, bool visit) {
  pending_ = ++requests_;
  pendingPath_ = std::move(path);
  pendingSelect_ = std::move(select);
  pendingFallback_.clear();
  pendingGone_ = false;
  pendingRefresh_ = false;
  pendingVisit_ = visit;
  if (options_.load) {
    options_.load(pendingPath_, pending_);
  }
}

void Browser::listed(uint64_t request, Listing listing) {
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
    return;
  }
  bool same = folder_ == pendingPath_;
  if (!same || !pendingRefresh_) {
    message_.clear();
  }
  folder_ = pendingPath_;
  if (pendingVisit_) {
    history_.visit(folder_);
  }
  if (!same && options_.shown) {
    options_.shown(folder_);
  }
  // Another folder shows none of the last one's opened.
  if (!same && !opened_.empty()) {
    opened_.clear();
    if (options_.outlined) {
      options_.outlined();
    }
  }
  address_.set(folder_);
  entries_ = std::move(listing.entries);
  if (!same) {
    selected_.set(std::nullopt);
    selection_.set({});
    revealing_.clear();
  }
  rebuild();
  if (!pendingSelect_.empty() || !same) {
    select(pendingSelect_);
  }
  if (options_.selected) {
    options_.selected();
  }
}

void Browser::showHidden(bool shown) {
  if (std::exchange(showHidden_, shown) != shown) {
    rebuild();
  }
}
void Browser::filter(Filter filter) {
  filter_ = std::move(filter);
  rebuild();
}
void Browser::sortBy(TableSort by) {
  sort_.set(std::move(by));
  rebuild();
}

void Browser::conventions(locale::Locale locale) {
  options_.locale = std::move(locale);
  rebuild();
}

// The entries to show, sorted, with each opened folder's contents beneath it, keeping the same
// entries selected.
void Browser::rebuild() {
  const auto *selected = selection();
  auto current = selected ? selected->path : std::string();
  auto keep = selectedPathsShown();
  shown_.clear();
  add(entries_, folder_, 0);
  if (!revealing_.empty() &&
      std::ranges::any_of(shown_, [this](const Item &item) { return item.path == revealing_; })) {
    keep = {std::exchange(revealing_, {})};
    current = keep.front();
  }
  selectPaths(keep, current);
}

void Browser::reveal(std::string path) {
  revealing_ = std::move(path);
  rebuild();
  if (revealing_.empty() && options_.selected) {
    options_.selected();
  }
}
void Browser::add(const std::vector<Entry> &entries, const std::string &folder, unsigned depth) {
  std::vector<Entry> kept;
  for (const auto &entry : entries) {
    if ((showHidden_ || !entry.hidden()) && (entry.folder || filter_.matches(entry.name))) {
      kept.push_back(entry);
    }
  }
  sort(kept, sort_.get(), options_.locale);
  for (auto &entry : kept) {
    auto path = join(folder, entry.name);
    auto opened = entry.folder ? opened_.find(path) : opened_.end();
    bool open = opened != opened_.end();
    shown_.push_back({std::move(entry), path, depth, open});
    if (open && opened->second.entries) {
      add(*opened->second.entries, path, depth + 1);
    }
  }
}

const Item *Browser::selection() const {
  auto index = selected_.get();
  return index && *index < shown_.size() ? &shown_[*index] : nullptr;
}
std::vector<const Item *> Browser::selectedItems() const {
  auto rows = selection_.get();
  if (auto current = selected_.get()) {
    rows.insert(*current);
  }
  std::vector<const Item *> result;
  for (auto row : rows) {
    if (row < shown_.size()) {
      result.push_back(&shown_[row]);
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
  // The table's order puts what is within a folder right after it, so only the last path kept can
  // hold the next.
  for (const auto *item : selectedItems()) {
    if (result.empty() || !beneath(item->path, result.back())) {
      result.push_back(item->path);
    }
  }
  return result;
}
void Browser::select(std::string_view name) {
  for (size_t i = 0; i < shown_.size() && !name.empty(); ++i) {
    if (shown_[i].depth == 0 && shown_[i].name == name) {
      selected_.set(i);
      selection_.set({i});
      return;
    }
  }
  selected_.set(std::nullopt);
  selection_.set({});
}
void Browser::selectPath(std::string_view path) { selectPaths({std::string(path)}, path); }
void Browser::selectPaths(const std::vector<std::string> &paths, std::string_view current) {
  std::set<std::string_view> wanted(paths.begin(), paths.end());
  std::optional<size_t> keyboard;
  std::set<size_t> rows;
  for (size_t i = 0; i < shown_.size(); ++i) {
    if (!wanted.contains(shown_[i].path)) {
      continue;
    }
    if (shown_[i].path == current) {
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
  selected_.set(keyboard);
  selection_.set(std::move(rows));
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
  auto opened = opened_.find(folder);
  if (opened == opened_.end() || !opened->second.entries) {
    return nullptr;
  }
  return named(*opened->second.entries, name);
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
  auto count = shown_.size();
  auto result = std::to_string(count) + (count == 1 ? " item" : " items");
  if (auto selected = selectedItems().size(); selected > 1) {
    result += ", " + std::to_string(selected) + " selected";
  }
  if (!showHidden_) {
    auto isHidden = [](const Entry &entry) { return entry.hidden(); };
    auto hidden = std::count_if(entries_.begin(), entries_.end(), isHidden);
    for (const auto &[path, opened] : opened_) {
      if (opened.entries) {
        hidden += std::count_if(opened.entries->begin(), opened.entries->end(), isHidden);
      }
    }
    if (hidden) {
      result += ", " + std::to_string(hidden) + " hidden";
    }
  }
  return result;
}

void Browser::open() {
  if (const auto *selected = selection()) {
    openEntry(*selected);
  }
}
void Browser::openEntry(const Item &item) {
  if (item.folder) {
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
  auto address = field("address", "Address", address_.bind(), {.compact = true});
  address.action = {owner.token(), [this] { go(trimmed(address_.get())); }};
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
  return row(std::move(key),
             {std::move(back), std::move(forward), std::move(up), std::move(address)});
}

Browser::Landing Browser::landing(std::optional<size_t> row) const {
  if (!row || *row >= shown_.size()) {
    return {folder_, std::nullopt};
  }
  const auto &item = shown_[*row];
  if (item.folder) {
    return {item.path, row};
  }
  // A file opened beneath a folder in the outline is in that folder, which is the row above it one
  // level out.
  for (auto above = *row; item.depth > 0 && above-- > 0;) {
    if (shown_[above].depth < item.depth) {
      return {shown_[above].path, above};
    }
  }
  return {parent(item.path), std::nullopt};
}

TableDrop Browser::dropping(std::optional<size_t> row, const DragOffer &offer) const {
  if (!options_.dropped || !offer.holds(kClipboardFiles)) {
    return {};
  }
  auto action = (offer.actions & window::kDragMove)   ? window::kDragMove
                : (offer.actions & window::kDragCopy) ? window::kDragCopy
                                                      : window::kDragNone;
  if (action == window::kDragNone) {
    return {};
  }
  auto where = landing(row);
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
    auto where = landing(row);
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

Element Browser::table(std::string key, const Lifetime &owner) {
  Table table;
  table.columns = {{std::string(kName), "Name", fill().atLeast(kLeastName)},
                   {std::string(kSize), "Size", fixed(80), true, true},
                   {std::string(kType), "Type", fixed(140)},
                   {std::string(kModified), "Modified", fixed(150), false, true}};
  table.count = shown_.size();
  table.row = [this](size_t index) {
    if (index >= shown_.size()) {
      return TableRow{};
    }
    const auto &item = shown_[index];
    auto disclosure = !options_.outline || !item.folder ? Disclosure::None
                      : item.open                       ? Disclosure::Open
                                                        : Disclosure::Closed;
    return TableRow{iconOf(item),
                    {item.name,
                     item.folder ? std::string() : formatSize(item.size, options_.locale),
                     item.type, formatTime(item.modified, options_.locale)},
                    item.depth,
                    disclosure,
                    dimmed_.contains(item.path),
                    item.path};
  };
  table.selected = selected_.bind();
  if (options_.multiple) {
    table.selection = selection_.bind();
  }
  table.sort = sort_.bind();
  table.widths = widths_.bind();
  table.contents = folder_;
  table.outline = options_.outline;
  table.disclose = [this](size_t index, bool open) {
    if (index < shown_.size()) {
      auto path = shown_[index].path;
      disclose(path, open);
    }
  };
  if (options_.menu) {
    table.menu = [this](std::optional<size_t>) { return options_.menu(); };
  }
  if (options_.drag) {
    table.drag = [this](size_t index) -> std::optional<DragOut> {
      if (index >= shown_.size()) {
        return std::nullopt;
      }
      // A row among several selected carries them all, and one carried alone, the folder it may
      // be within, draws its own picture and name.
      const auto *item = &shown_[index];
      auto paths = std::vector<std::string>{item->path};
      if (auto selected = selectedItems();
          selected.size() > 1 && std::ranges::find(selected, item) != selected.end()) {
        paths = selectedPaths();
        if (paths.size() == 1) {
          item = *std::ranges::find_if(
              selected, [&](const Item *chosen) { return chosen->path == paths.front(); });
        }
      }
      // Handed to the program it is dropped on, to change as far as this program may, unless
      // there are more than a drag hands over.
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
    };
  }
  if (options_.dropped) {
    table.dropping = [this](const TableSpot &at, const DragOffer &offer) {
      return dropping(at.row, offer);
    };
    table.dropped = [this](const TableSpot &at, uint8_t action,
                           std::vector<window::ClipboardItem> items) {
      drop(at.row, action, std::move(items));
    };
  }
  table.resized = {owner.token(), [this] {
                     if (options_.resized) {
                       options_.resized();
                     }
                   }};
  table.selectionChanged = {owner.token(), [this] {
                              if (options_.selected) {
                                options_.selected();
                              }
                            }};
  table.sorted = {owner.token(), [this] {
                    rebuild();
                    if (options_.sorted) {
                      options_.sorted();
                    }
                  }};
  auto result = ui::table(std::move(key), std::move(table), {owner.token(), [this] { open(); }});
  result.label = "Files";
  result.height = fill();
  return result;
}

Element Browser::view(std::string key, const Lifetime &owner) {
  auto files = table("files", owner);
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
                .opened = [this](const Item &item) { choose(item); },
                .selected =
                    [this] {
                      // A file selected names what the dialog would choose, as in Windows, and in
                      // a Choose Folder dialog a folder does.
                      const auto *selected = browser_.selection();
                      if (selected && (selected->folder == (request_.mode == Mode::Folder))) {
                        name_.set(selected->name);
                      }
                      preview_.follow(selected);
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
                .dropped = options_.dropped}),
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
  browser_.filter(filters_.front());
  // Each request starts with the folder's contents alone and nothing selected, whichever folder it
  // shows.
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

std::string FileDialog::where() const {
  const auto *selected = browser_.selection();
  return selected ? parent(selected->path) : browser_.folder();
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
  // A path goes to its folder: for Open, a file there is selected; for Save, its name is kept.
  if (typed.find('/') != std::string::npos) {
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
  // A name there spelled otherwise, which volumes take as the same, is the one chosen.
  const auto *entry = browser_.find(folder, typed);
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
  std::vector<Element> parts{browser_.toolbar("toolbar", lifetime_),
                             browser_.table("files", lifetime_)};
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
    auto question = paragraph("question", std::move(asked));
    auto buttons = row(
        "answer", {spacer("gap"),
                   defaultButton("replace",
                                 replacing_ ? "Replace"
                                 : folders  ? "Choose"
                                            : "Save",
                                 {lifetime_.token(), [this] { replace(); }}),
                   button("keep", "Cancel", {lifetime_.token(), [this] { confirming_.clear(); }})});
    auto confirm =
        dialog("replace", folders ? "Confirm Choose Folder" : "Confirm Save As",
               column("confirm", {std::move(question), std::move(buttons)}), 360,
               caution_.empty() ? 96 : 116, {lifetime_.token(), [this] { confirming_.clear(); }});
    confirm.focus = true;
    confirm.escape = true;
    result.popups.push_back(std::move(confirm));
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
  result.focusOn = request_.mode == Mode::Save ? "name" : "files";
  result.intercept = intercept;
  return result;
}
} // namespace desktop::ui::files
