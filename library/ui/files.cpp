#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <ui/files/browser.h>
#include <ui/files/dialog.h>
#include <utility>

// Browsing folders, and the open and save dialogs built on it. Nothing here reads a volume; see
// library/ui/files.md.
namespace desktop::ui::files {
namespace {
char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

// Orders names ignoring case, then by case, so the order is total and the same every time.
int compareNames(std::string_view left, std::string_view right) {
  auto length = std::min(left.size(), right.size());
  for (size_t i = 0; i < length; ++i) {
    if (auto a = lower(left[i]), b = lower(right[i]); a != b) {
      return a < b ? -1 : 1;
    }
  }
  if (left.size() != right.size()) {
    return left.size() < right.size() ? -1 : 1;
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

// An entry as a table row: its picture, name, size and time.
TableRow rowOf(const Entry &entry) {
  return {entry.folder ? Icon::Folder : Icon::File,
          {entry.name, entry.folder ? std::string() : formatSize(entry.size),
           formatTime(entry.modified)}};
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

void sort(std::vector<Entry> &entries, const TableSort &by) {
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
    } else {
      order = compareNames(left.name, right.name);
    }
    return by.descending ? order > 0 : order < 0;
  });
}

std::string formatSize(uint64_t bytes) {
  if (bytes < 1024) {
    return std::to_string(bytes) + (bytes == 1 ? " byte" : " bytes");
  }
  static constexpr const char *kUnits[] = {"KB", "MB", "GB", "TB", "PB"};
  double value = static_cast<double>(bytes) / 1024;
  size_t unit = 0;
  while (value >= 1024 && unit + 1 < std::size(kUnits)) {
    value /= 1024;
    ++unit;
  }
  char text[32];
  // One decimal below ten, as long as rounding does not make it ten.
  if (value < 9.95) {
    std::snprintf(text, sizeof(text), "%.1f %s", value, kUnits[unit]);
  } else {
    std::snprintf(text, sizeof(text), "%.0f %s", value, kUnits[unit]);
  }
  return text;
}

std::string formatTime(uint64_t seconds) {
  if (seconds == 0) {
    return {};
  }
  auto time = static_cast<std::time_t>(seconds);
  std::tm local{};
  if (!localtime_r(&time, &local)) {
    return {};
  }
  char text[32];
  std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &local);
  return text;
}

bool Filter::matches(std::string_view file) const {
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
  // A navigation under way is newer than the folder shown, so it is left to finish.
  if (!folder_.empty() && !pending_) {
    const auto *selected = selection();
    request(folder_, selected ? selected->name : std::string(), false);
  }
}

void Browser::request(std::string path, std::string select, bool visit) {
  pending_ = ++requests_;
  pendingPath_ = std::move(path);
  pendingSelect_ = std::move(select);
  pendingFallback_.clear();
  pendingGone_ = false;
  pendingVisit_ = visit;
  if (options_.load) {
    options_.load(pendingPath_, pending_);
  }
}

void Browser::listed(uint64_t request, Listing listing) {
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
  message_.clear();
  bool same = folder_ == pendingPath_;
  folder_ = pendingPath_;
  if (pendingVisit_) {
    history_.visit(folder_);
  }
  if (!same && options_.shown) {
    options_.shown(folder_);
  }
  address_.set(folder_);
  entries_ = std::move(listing.entries);
  if (!same) {
    selected_.set(std::nullopt);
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

// The entries to show, sorted, keeping the same entry selected.
void Browser::rebuild() {
  const auto *selected = selection();
  auto keep = selected ? selected->name : std::string();
  shown_.clear();
  for (const auto &entry : entries_) {
    if ((showHidden_ || !entry.hidden()) && (entry.folder || filter_.matches(entry.name))) {
      shown_.push_back(entry);
    }
  }
  sort(shown_, sort_.get());
  select(keep);
}

const Entry *Browser::selection() const {
  auto index = selected_.get();
  return index && *index < shown_.size() ? &shown_[*index] : nullptr;
}
void Browser::select(std::string_view name) {
  std::optional<size_t> found;
  for (size_t i = 0; i < shown_.size() && !name.empty(); ++i) {
    if (shown_[i].name == name) {
      found = i;
      break;
    }
  }
  selected_.set(found);
}
const Entry *Browser::find(std::string_view name) const {
  for (const auto &entry : entries_) {
    if (entry.name == name) {
      return &entry;
    }
  }
  return nullptr;
}

std::string Browser::status() const {
  if (!message_.empty()) {
    return message_;
  }
  if (folder_.empty()) {
    return pending_ ? "Opening " + pendingPath_ + "..." : std::string();
  }
  auto count = shown_.size();
  auto result = std::to_string(count) + (count == 1 ? " item" : " items");
  if (!showHidden_) {
    auto hidden = std::count_if(entries_.begin(), entries_.end(),
                                [](const Entry &entry) { return entry.hidden(); });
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
void Browser::openEntry(const Entry &entry) {
  if (entry.folder) {
    request(join(folder_, entry.name), {}, true);
    return;
  }
  auto opened = options_.opened;
  auto copy = entry;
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

Element Browser::table(std::string key, const Lifetime &owner) {
  Table table;
  table.columns = {{std::string(kName), "Name"},
                   {std::string(kSize), "Size", fixed(80), true},
                   {std::string(kModified), "Modified", fixed(124)}};
  table.count = shown_.size();
  table.row = [this](size_t index) {
    return index < shown_.size() ? rowOf(shown_[index]) : TableRow{};
  };
  table.selected = selected_.bind();
  table.sort = sort_.bind();
  table.contents = folder_;
  table.selectionChanged = {owner.token(), [this] {
                              if (options_.selected) {
                                options_.selected();
                              }
                            }};
  table.sorted = {owner.token(), [this] { rebuild(); }};
  auto result = ui::table(std::move(key), std::move(table), {owner.token(), [this] { open(); }});
  result.label = "Files";
  result.height = fill();
  return result;
}

Element Browser::view(std::string key, const Lifetime &owner) {
  auto shown = label("status", status(), LabelStyle::Secondary);
  return column(std::move(key),
                {toolbar("toolbar", owner), table("files", owner), std::move(shown)});
}

FileDialog::FileDialog(std::function<void(std::string path, uint64_t request)> load,
                       std::string home)
    : browser_({.load = std::move(load),
                .opened =
                    [this](const Entry &entry) {
                      name_.set(entry.name);
                      accept();
                    },
                .selected =
                    [this] {
                      // A file selected names what the dialog would choose, as in Windows.
                      if (const auto *selected = browser_.selection();
                          selected && !selected->folder) {
                        name_.set(selected->name);
                      }
                    },
                .shown =
                    [this](const std::string &folder) {
                      if (folderShown) {
                        folderShown(folder);
                      }
                    }}),
      home_(std::move(home)) {}

void FileDialog::show(Request request) {
  request_ = std::move(request);
  shown_ = true;
  message_.clear();
  confirming_.clear();
  filters_ = request_.filters;
  filters_.push_back({"All files", {}});
  type_.set(filters_.front().label());
  browser_.filter(filters_.front());
  name_.set(request_.mode == Mode::Save ? request_.name : std::string());
  // The folder it showed last time is listed again only if the request names it, so it is heard
  // now; another folder is heard when its listing arrives.
  if (folderShown && !browser_.folder().empty()) {
    folderShown(browser_.folder());
  }
  browser_.go(request_.path.empty() ? home_ : request_.path, home_);
}

void FileDialog::cancel() {
  if (!std::exchange(shown_, false)) {
    return;
  }
  confirming_.clear();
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

void FileDialog::accept() {
  message_.clear();
  auto typed = trimmed(name_.get());
  const auto &folder = browser_.folder();
  if (typed.empty()) {
    // With no name, Open opens a selected folder.
    if (const auto *selected = browser_.selection(); selected && selected->folder) {
      browser_.open();
    } else {
      message_ = request_.mode == Mode::Save ? "Type a name to save as." : "Choose a file.";
    }
    return;
  }
  if (folder.empty()) {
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
  auto path = join(folder, typed);
  const auto *entry = browser_.find(typed);
  if (entry && entry->folder) {
    name_.set({});
    browser_.go(path);
    return;
  }
  if (request_.mode == Mode::Open) {
    if (!entry) {
      message_ = typed + " is not in this folder.";
      return;
    }
    finish(path);
    return;
  }
  if (entry) {
    confirming_ = path;
    return;
  }
  finish(path);
}

void FileDialog::replace() {
  if (!confirming_.empty()) {
    finish(confirming_);
  }
}

Element FileDialog::content() {
  bool save = request_.mode == Mode::Save;
  std::vector<std::string> types;
  for (const auto &filter : filters_) {
    types.push_back(filter.label());
  }
  auto name = field("name", "", name_.bind(), {.compact = true});
  auto status =
      label("message", message_.empty() ? browser_.status() : message_, LabelStyle::Secondary);
  status.width = fill();
  auto result = column(
      "dialog",
      {browser_.toolbar("toolbar", lifetime_), browser_.table("files", lifetime_),
       grid("names", {labelled("name-row", label("name-label", "File name:"), {std::move(name)}),
                      labelled("type-row", label("type-label", "Files of type:"),
                               {comboBox("type", std::move(types), type_.bind(),
                                         {lifetime_.token(), [this] { filterChanged(); }})})}),
       row("buttons",
           {std::move(status),
            defaultButton("accept", save ? "Save" : "Open",
                          {lifetime_.token(), [this] { accept(); }}, !browser_.folder().empty()),
            button("cancel", "Cancel", {lifetime_.token(), [this] { cancel(); }})})});
  if (!confirming_.empty()) {
    auto question = paragraph("question", leaf(confirming_) + " already exists. Replace it?");
    auto buttons = row(
        "answer", {spacer("gap"),
                   defaultButton("replace", "Replace", {lifetime_.token(), [this] { replace(); }}),
                   button("keep", "Cancel", {lifetime_.token(), [this] { confirming_.clear(); }})});
    auto confirm = dialog("replace", "Confirm Save As",
                          column("confirm", {std::move(question), std::move(buttons)}), 360, 96,
                          {lifetime_.token(), [this] { confirming_.clear(); }});
    confirm.focus = true;
    confirm.escape = true;
    result.popups.push_back(std::move(confirm));
  }
  return result;
}

Popup FileDialog::popup() {
  auto title =
      request_.title.empty() ? (request_.mode == Mode::Save ? "Save As" : "Open") : request_.title;
  auto result = dialog(kPopup, std::move(title), content(), kWidth, kHeight,
                       {lifetime_.token(), [this] { cancel(); }});
  result.escape = true;
  result.focusOn = request_.mode == Mode::Save ? "name" : "files";
  result.intercept = intercept;
  return result;
}
} // namespace desktop::ui::files
