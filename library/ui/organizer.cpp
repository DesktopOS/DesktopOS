#include <algorithm>
#include <chrono>
#include <filesystem/name.h>
#include <ui/files/organizer.h>
#include <ui/host.h>
#include <utility>
#include <window/window.h>

// Cutting, copying, pasting, deleting and renaming a browser's files and making folders, in the
// window showing it. See library/ui/files.md#cut-copy-paste-and-delete and
// #new-folders-and-renaming.
namespace desktop::ui::files {
namespace {
// How long a request may take before the notice shows how far it has come, and how often it is
// looked at.
constexpr auto kShownAfter = std::chrono::seconds(2);
constexpr auto kFollowedEvery = std::chrono::milliseconds(250);

// A file's name, or how many there are when there are more than one, as the status line and the
// notice say what is done to them.
std::string named(const std::vector<std::string> &paths) {
  return paths.size() == 1 ? leaf(paths.front()) : std::to_string(paths.size()) + " items";
}

std::string trimmed(std::string_view text) {
  auto first = text.find_first_not_of(" \t");
  if (first == std::string_view::npos) {
    return {};
  }
  return std::string(text.substr(first, text.find_last_not_of(" \t") - first + 1));
}

// Where a name's extension begins, which renaming leaves unselected: its last dot, unless that
// begins the name, and the end for a folder.
size_t extensionAt(std::string_view name, bool folder) {
  auto dot = name.rfind('.');
  return folder || dot == std::string_view::npos || dot == 0 ? name.size() : dot;
}
} // namespace

Organizer::Organizer(base::Executor &executor, WindowHost &host, Browser &browser,
                     const Lifetime &owner, std::function<void(window::Status)> status)
    : executor_(executor), host_(host), browser_(browser), owner_(owner), transfers_(executor),
      edits_(executor), status_(std::move(status)) {}

void Organizer::readClipboard() {
  host_.perform([this] { return readHeld(); });
}

void Organizer::observe(const window::Event &event) {
  // Another window may have changed the clipboard while this one was not focused.
  if (event.kind == window::Input::kFocused) {
    readClipboard();
  }
  if (event.kind == window::Input::kFocused || event.kind == window::Input::kUnfocused) {
    looking_ = event.kind == window::Input::kFocused;
  }
  if (event.kind == window::Input::kFocused || event.kind == window::Input::kStatusSeen) {
    finished_.clear();
    unseen_ = {};
  }
}

std::vector<Command> Organizer::commands(bool focused, bool asked) {
  bool free = !asked && !asking();
  focused = focused && free;
  bool selected = focused && !browser_.selectedPaths().empty();
  std::vector<Command> commands;
  commands.push_back({.id = "cut",
                      .title = "Cut",
                      .separated = true,
                      .keywords = {"move", "clipboard"},
                      .chord = Chord::request('x'),
                      .enabled = selected,
                      .run = [this] { cut(true); }});
  commands.push_back({.id = "copy",
                      .title = "Copy",
                      .keywords = {"clipboard", "duplicate"},
                      .chord = Chord::request('c'),
                      .enabled = selected,
                      .run = [this] { cut(false); }});
  commands.push_back({.id = "paste",
                      .title = "Paste",
                      .keywords = {"clipboard"},
                      .chord = Chord::request('v'),
                      .enabled = focused && canPaste_,
                      .run = [this] { paste(pasteFolder()); }});
  commands.push_back({.id = "rename",
                      .title = "Rename\u2026",
                      .keywords = {"name", "move"},
                      .chord = Chord::parse("F2").value_or(Chord()),
                      .enabled = focused && browser_.selectedItems().size() == 1,
                      .run = [this] { rename(); }});
  commands.push_back({.id = "delete",
                      .title = "Delete",
                      .keywords = {"remove", "erase"},
                      .chord = Chord::parse("Delete").value_or(Chord()),
                      .enabled = selected,
                      .run = [this] { confirmDelete(); }});
  commands.push_back({.id = "new-folder",
                      .title = "New Folder\u2026",
                      .keywords = {"make", "create", "directory", "mkdir"},
                      .chord = Chord::parse("Ctrl+Shift+N").value_or(Chord()),
                      .enabled = free && !browser_.folder().empty(),
                      .run = [this] { newFolder(); }});
  return commands;
}

std::vector<Element> Organizer::menu(const Commands &commands) {
  const auto *item = browser_.selection();
  bool many = browser_.selectedItems().size() > 1;
  auto keys = [&](std::string_view id) {
    const auto *command = commands.find(id);
    return command ? commands.chord(*command).text() : std::string();
  };
  auto act = [this](std::function<void()> run) {
    return Action{owner_.token(), [this, run = std::move(run)] {
                    run();
                    host_.invalidate();
                  }};
  };
  std::vector<Element> items;
  items.push_back(menuItem("cut", "Cut", act([this] { cut(true); }), item != nullptr,
                           MenuMark::None, keys("cut")));
  items.push_back(menuItem("copy", "Copy", act([this] { cut(false); }), item != nullptr,
                           MenuMark::None, keys("copy")));
  items.push_back(menuItem("paste", "Paste", act([this, beside = pasteFolder()] { paste(beside); }),
                           canPaste_, MenuMark::None, keys("paste")));
  if (item && item->folder && !many) {
    items.push_back(menuItem("paste-into", "Paste Into Folder",
                             act([this, into = item->path] { paste(into); }), canPaste_));
  }
  items.push_back(separator("gap"));
  items.push_back(menuItem("rename", "Rename\u2026", act([this] { rename(); }), item && !many,
                           MenuMark::None, keys("rename")));
  items.push_back(menuItem("delete", "Delete", act([this] { confirmDelete(); }), item != nullptr,
                           MenuMark::None, keys("delete")));
  items.push_back(separator("making"));
  items.push_back(menuItem("new-folder", "New Folder\u2026", act([this] { newFolder(); }),
                           !browser_.folder().empty(), MenuMark::None, keys("new-folder")));
  return items;
}

Popup Organizer::question() {
  if (close_) {
    return closingQuestion();
  }
  if (naming_ != Naming::None) {
    return namingQuestion();
  }
  auto cancel = Action{owner_.token(), [this] { deleting_.clear(); }};
  bool one = deleting_.size() == 1;
  auto asked = paragraph(
      "question", one ? "Delete " + leaf(deleting_.front()) +
                            (deletingFolders_ ? " and everything in it" : "") +
                            "? This cannot be undone."
                      : "Delete these " + std::to_string(deleting_.size()) + " items" +
                            (deletingFolders_ ? ", and everything in the folders among them" : "") +
                            "? This cannot be undone.");
  auto buttons =
      row("answer",
          {spacer("gap"), defaultButton("delete", "Delete", {owner_.token(), [this] { remove(); }}),
           button("keep", "Cancel", cancel)});
  auto title = !one ? "Delete Items" : deletingFolders_ ? "Delete Folder" : "Delete File";
  auto result = dialog("delete", title, column("confirm", {std::move(asked), std::move(buttons)}),
                       380, 96, cancel);
  result.focus = true;
  result.escape = true;
  return result;
}

std::string Organizer::pasteFolder() const {
  const auto *item = browser_.selection();
  return item ? parent(item->path) : browser_.folder();
}

void Organizer::cut(bool moving) {
  auto paths = browser_.selectedPaths();
  if (paths.empty()) {
    return;
  }
  FileList files{moving, std::move(paths)};
  host_.perform([this, files = std::move(files)] { return writeClipboard(files); });
}

base::Async<bool> Organizer::writeClipboard(FileList files) {
  if (!co_await host_.window().writeClipboard(clipboardItems(files))) {
    if (running_) {
      browser_.report("Could not copy " + named(files.paths) + ".");
    }
    co_return false;
  }
  if (running_) {
    held(std::move(files));
  }
  co_return true;
}

base::Async<bool> Organizer::readHeld() {
  std::string data;
  if (!co_await host_.window().readClipboard(kClipboardFiles, data) || !running_) {
    co_return false;
  }
  held(parseClipboard(data));
  co_return true;
}

void Organizer::held(std::optional<FileList> files) {
  canPaste_ = files.has_value();
  std::set<std::string> dimmed;
  if (files && files->cut) {
    dimmed.insert(files->paths.begin(), files->paths.end());
  }
  browser_.dim(std::move(dimmed));
}

void Organizer::paste(std::string folder) {
  host_.perform([this, folder = std::move(folder)] { return pasteInto(folder); });
}

base::Async<bool> Organizer::pasteInto(std::string folder) {
  std::string data;
  if (!co_await host_.window().readClipboard(kClipboardFiles, data) || !running_) {
    co_return false;
  }
  auto files = parseClipboard(data);
  held(files);
  if (!files) {
    browser_.report("The clipboard holds no files to paste.");
    co_return true;
  }
  transfer(std::move(*files), std::move(folder), true);
  co_return true;
}

void Organizer::transfer(FileList files, std::string folder, bool pasted) {
  auto into = leaf(folder);
  auto what = named(files.paths) + " to " + (into.empty() ? folder : into);
  auto moved = files;
  began((files.cut ? "Moving " : "Copying ") + what, (files.cut ? "Moved " : "Copied ") + what,
        transfers_.paste(std::move(moved), std::move(folder),
                         [this, files = std::move(files), pasted](Operations::Result done) {
                           if (pasted && files.cut && done.ok()) {
                             held(std::nullopt);
                             host_.perform([this, files] { return clearClipboard(files); });
                           }
                           ended(done);
                         }));
}

void Organizer::began(std::string title, std::string finished,
                      std::shared_ptr<Operations::Job> job) {
  if (!job) {
    return;
  }
  underWay_.push_back({std::move(title), std::move(finished), std::move(job)});
  say();
  if (!following_) {
    following_ = true;
    host_.perform([this] { return follow(); });
  }
}

void Organizer::ended(const Operations::Result &done) {
  if (!looking_ && !done.canceled) {
    unseen_.add(done.failures);
    if (showing_ && done.ok()) {
      finished_.push_back(underWay_.front().finished);
    }
  }
  underWay_.pop_front();
  failures_.add(done.failures);
  showing_ = showing_ && !underWay_.empty();
  if (underWay_.empty()) {
    close_ = nullptr;
  }
  progress_ = underWay_.empty() ? Progress() : underWay_.front().job->progress();
  say();
  tell();
  browser_.refresh();
  host_.invalidate();
}

base::Async<bool> Organizer::follow() {
  while (running_ && !underWay_.empty()) {
    timer_.setAfter(kFollowedEvery);
    (void)co_await base::Awaitable(executor_, timer_.handle());
    if (!running_ || underWay_.empty()) {
      break;
    }
    progress_ = underWay_.front().job->progress();
    if (!showing_ && progress_.elapsed >= kShownAfter) {
      showing_ = true;
      say();
    }
    if (showing_) {
      tell();
      host_.invalidate();
    }
  }
  following_ = false;
  co_return true;
}

void Organizer::say() {
  browser_.busy(!editing_.empty()                 ? editing_
                : !underWay_.empty() && !showing_ ? underWay_.front().title + "..."
                                                  : std::string());
}

void Organizer::tell() {
  if (!status_) {
    return;
  }
  if (auto shown = doing()) {
    status_(statusOf(*shown));
  } else if (underWay_.empty()) {
    status_(statusOf(finished_, unseen_));
  }
}

std::optional<Notice::Doing> Organizer::doing() const {
  if (!showing_ || underWay_.empty()) {
    return std::nullopt;
  }
  const auto &first = underWay_.front();
  auto title = first.title;
  if (auto waiting = underWay_.size() - 1) {
    title += " (" + std::to_string(waiting) + " more waiting)";
  }
  return Notice::Doing{std::move(title), progress_, first.job->canceled(), {}};
}

std::optional<Element> Organizer::notice() {
  Notice notice{.doing = doing(), .failures = failures_};
  if (notice.doing) {
    notice.failures.add(progress_.failures);
    notice.doing->cancel = {owner_.token(), [this] {
                              if (!underWay_.empty()) {
                                underWay_.front().job->cancel();
                              }
                              returnFocus();
                            }};
  } else if (notice.failures.empty()) {
    return std::nullopt;
  }
  notice.close = {owner_.token(), [this] {
                    failures_ = {};
                    returnFocus();
                  }};
  return notice.view("notice", browser_.conventions());
}

void Organizer::returnFocus() {
  if (const auto *table = host_.tree().find(browser_.keyboard())) {
    host_.tree().focusOn(table->id);
  }
}

bool Organizer::mayClose(std::function<void()> close) {
  if (underWay_.empty()) {
    return true;
  }
  close_ = std::move(close);
  return false;
}

Popup Organizer::closingQuestion() {
  auto keep = Action{owner_.token(), [this] { close_ = nullptr; }};
  auto stop = Action{owner_.token(), [this] {
                       if (auto close = std::exchange(close_, nullptr)) {
                         close();
                       }
                     }};
  auto asked = paragraph("question", underWay_.front().title + " is not finished. Stop it?");
  auto buttons = row("answer", {spacer("gap"), defaultButton("stop", "Stop and Close", stop),
                                button("keep", "Keep Open", keep)});
  auto result = dialog("close", "Close Window",
                       column("confirm", {std::move(asked), std::move(buttons)}), 380, 96, keep);
  result.focus = true;
  result.escape = true;
  return result;
}

void Organizer::stop() {
  running_ = false;
  timer_.setAfter(std::chrono::nanoseconds(0));
  edits_.stop();
  transfers_.stop();
}

base::Async<bool> Organizer::finish() {
  running_ = false;
  timer_.setAfter(std::chrono::nanoseconds(0));
  auto edits = edits_.finish();
  auto transfers = transfers_.finish();
  co_await edits;
  co_return co_await transfers;
}

base::Async<bool> Organizer::clearClipboard(FileList files) {
  std::string data;
  if (!co_await host_.window().readClipboard(kClipboardFiles, data) || !running_) {
    co_return false;
  }
  auto holding = parseClipboard(data);
  if (!holding || holding->cut != files.cut || holding->paths != files.paths) {
    co_return false;
  }
  co_return co_await host_.window().writeClipboard(std::vector<window::ClipboardItem>{});
}

void Organizer::confirmDelete() {
  deleting_ = browser_.selectedPaths();
  deletingFolders_ = 0;
  for (const auto *item : browser_.selectedItems()) {
    if (item->folder) {
      ++deletingFolders_;
    }
  }
}

void Organizer::newFolder() {
  auto folder = pasteFolder();
  if (folder.empty() || asking()) {
    return;
  }
  std::string offered = "New Folder";
  for (unsigned attempt = 2; taken(folder, offered); ++attempt) {
    offered = "New Folder " + std::to_string(attempt);
  }
  naming_ = Naming::Folder;
  namingAt_ = std::move(folder);
  nameRefused_.clear();
  nameSelected_ = {0, offered.size()};
  name_.set(std::move(offered));
}

void Organizer::rename() {
  auto selected = browser_.selectedItems();
  if (selected.size() != 1 || asking()) {
    return;
  }
  const auto &item = *selected.front();
  naming_ = Naming::Rename;
  namingAt_ = item.path;
  nameRefused_.clear();
  nameSelected_ = {0, extensionAt(item.name, item.folder)};
  name_.set(item.name);
}

bool Organizer::taken(const std::string &folder, std::string_view name,
                      std::string_view except) const {
  const auto *entry = browser_.find(folder, name);
  return entry && !(!except.empty() && filesystem::sameName(entry->name, except));
}

void Organizer::name() {
  auto typed = trimmed(name_.get());
  if (typed.empty()) {
    nameRefused_ = "Type a name.";
    return;
  }
  if (typed == "." || typed == ".." || typed.find('/') != std::string::npos) {
    nameRefused_ = typed.find('/') != std::string::npos ? "A name cannot hold a slash."
                                                        : "A name cannot be . or ..";
    return;
  }
  if (naming_ == Naming::Folder) {
    if (taken(namingAt_, typed)) {
      nameRefused_ = typed + " already exists.";
      return;
    }
    naming_ = Naming::None;
    editing_ = "Making " + typed + "...";
    say();
    edits_.makeFolder(namingAt_, typed, [this](Operations::Result done) { made(done); });
    return;
  }
  auto path = namingAt_;
  if (typed == leaf(path)) {
    naming_ = Naming::None;
    return;
  }
  if (taken(parent(path), typed, leaf(path))) {
    nameRefused_ = typed + " already exists.";
    return;
  }
  naming_ = Naming::None;
  editing_ = "Renaming " + leaf(path) + "...";
  say();
  edits_.rename(path, typed, [this](Operations::Result done) { made(done); });
}

void Organizer::made(Operations::Result done) {
  editing_.clear();
  say();
  failures_.add(done.failures);
  if (!done.made.empty()) {
    browser_.reveal(done.made.front());
  }
  browser_.refresh();
  host_.invalidate();
}

Popup Organizer::namingQuestion() {
  bool folder = naming_ == Naming::Folder;
  auto cancel = Action{owner_.token(), [this] { naming_ = Naming::None; }};
  auto typed = field("name", "", name_.bind(), {.compact = true, .selected = nameSelected_});
  auto why = label("why", nameRefused_, LabelStyle::Secondary);
  auto buttons = row("answer", {spacer("gap"),
                                defaultButton("accept", folder ? "Create" : "Rename",
                                              {owner_.token(), [this] { name(); }}),
                                button("keep", "Cancel", cancel)});
  auto names =
      grid("names", {labelled("name-row", label("name-label", "Name:"), {std::move(typed)})});
  auto content = column("naming", {std::move(names), std::move(why), std::move(buttons)});
  auto result = dialog(folder ? "new-folder" : "rename", folder ? "New Folder" : "Rename",
                       std::move(content), 360, 88, cancel);
  result.focus = true;
  result.escape = true;
  result.focusOn = "name";
  return result;
}

void Organizer::remove() {
  auto paths = std::exchange(deleting_, {});
  auto what = named(paths);
  began("Deleting " + what, "Deleted " + what,
        transfers_.remove(std::move(paths), [this](Operations::Result done) { ended(done); }));
}
} // namespace desktop::ui::files
