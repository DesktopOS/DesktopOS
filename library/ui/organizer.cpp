#include <algorithm>
#include <chrono>
#include <filesystem/name.h>
#include <memory>
#include <set>
#include <ui/files/organizer.h>
#include <ui/host.h>
#include <utility>
#include <window/window.h>

// Cutting, copying, pasting, deleting and renaming a browser's files, making folders and undoing
// these, in the window showing it. See library/ui/files.md#cut-copy-paste-and-delete, #undo and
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

// How many requests a window remembers for undoing.
constexpr size_t kMostUndone = 100;

// Within a sentence: "Move of 3 items" as "move of 3 items".
std::string within(std::string what) {
  if (!what.empty() && what.front() >= 'A' && what.front() <= 'Z') {
    what.front() = static_cast<char>(what.front() - 'A' + 'a');
  }
  return what;
}

const char *nameOf(Choice choice) {
  switch (choice) {
  case Choice::Replace:
    return "Replace";
  case Choice::Skip:
    return "Skip";
  case Choice::KeepBoth:
    break;
  }
  return "Keep both";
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
                     const Lifetime &owner, std::function<void(window::Status)> status,
                     std::function<void()> changed)
    : executor_(executor), host_(host), browser_(browser), owner_(owner), transfers_(executor),
      edits_(executor), status_(std::move(status)), changed_(std::move(changed)) {}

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

std::vector<Command> Organizer::history(bool free, bool asked) {
  bool still = free && !asked && !asking() && !undoing_ && !busy();
  std::vector<Command> commands;
  commands.push_back({.id = "undo",
                      .title = done_.empty() ? std::string("Undo") : "Undo " + done_.back().what,
                      .separated = true,
                      .keywords = {"back", "restore"},
                      .chord = Chord::parse("Super+Z").value_or(Chord()),
                      .enabled = still && !done_.empty(),
                      .run = [this] { undo(); }});
  commands.push_back(
      {.id = "redo",
       .title = undone_.empty() ? std::string("Redo") : "Redo " + undone_.back().what,
       .keywords = {"again"},
       .chord = Chord::parse("Super+Shift+Z").value_or(Chord()),
       .enabled = still && !undone_.empty(),
       .run = [this] { undo(true); }});
  return commands;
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
                      .keywords = {"remove", "erase", "trash"},
                      .chord = Chord::parse("Delete").value_or(Chord()),
                      .enabled = selected,
                      .run = [this] { remove(false); }});
  commands.push_back({.id = "delete-permanently",
                      .title = "Delete Permanently\u2026",
                      .keywords = {"remove", "erase"},
                      .chord = Chord::parse("Shift+Delete").value_or(Chord()),
                      .enabled = selected,
                      .run = [this] { remove(true); }});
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
  items.push_back(menuItem("delete", "Delete", act([this] { remove(false); }), item != nullptr,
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
  return !deleting_.empty() ? deletingQuestion() : clashQuestion();
}

Popup Organizer::deletingQuestion() {
  auto cancel = Action{owner_.token(), [this] {
                         deleting_.clear();
                         if (deletingToUndo_) {
                           leaveUndone();
                         }
                       }};
  bool one = deleting_.size() == 1;
  auto what = one ? leaf(deleting_.front()) + (deletingFolders_ ? " and everything in it" : "")
                  : "these " + std::to_string(deleting_.size()) + " items" +
                        (deletingFolders_ ? ", and everything in the folders among them" : "");
  auto verb = std::string(redoing_ ? "Redo" : "Undo");
  auto asked = !deletingToUndo_ ? "Permanently delete " + what + "?"
                                : verb + "ing this permanently deletes " + what + ".";
  auto question = paragraph("question", asked + " This cannot be undone.");
  auto accept = deletingToUndo_ ? verb : std::string("Delete");
  auto buttons =
      row("answer", {spacer("gap"),
                     defaultButton("delete", accept, {owner_.token(), [this] { removeAsked(); }}),
                     button("keep", "Cancel", cancel)});
  auto title = deletingToUndo_    ? verb.c_str()
               : !one             ? "Delete Items"
               : deletingFolders_ ? "Delete Folder"
                                  : "Delete File";
  auto result =
      dialog("delete", title, column("confirm", {std::move(question), std::move(buttons)}), 380, 96,
             cancel);
  result.focus = true;
  result.escape = true;
  return result;
}

// What to do about the files of a paste whose names are taken: for one, buttons that each do it;
// for several, a table of them, whose selected rows the buttons choose for, all of them at first.
Popup Organizer::clashQuestion() {
  auto &asked = *clashing_.front();
  const auto &locale = browser_.conventions();
  auto cancel = Action{owner_.token(), [this] { clashing_.pop_front(); }};
  auto into = leaf(asked.folder).empty() ? asked.folder : leaf(asked.folder);
  auto describe = [&](const Clash::Side &side) {
    auto time = formatTime(side.modified, locale);
    auto what = side.folder ? std::string("Folder") : formatSize(side.size, locale);
    return time.empty() ? what : what + ", " + time;
  };
  bool lost = std::ranges::any_of(asked.clashes, [](const Clash &each) { return !each.trashed; });
  auto note = label("note",
                    lost ? "What is replaced is permanently deleted."
                         : "What is replaced goes to the Trash.",
                    LabelStyle::Secondary);
  std::vector<Element> parts;
  float width = 420, height = 0;
  if (asked.clashes.size() == 1) {
    const auto &clash = asked.clashes.front();
    auto choose = [&](Choice choice) {
      return Action{owner_.token(), [this, choice] {
                      clashing_.front()->choices.front() = choice;
                      answer();
                    }};
    };
    auto folder = leaf(parent(clash.target));
    parts.push_back(paragraph("question", leaf(clash.target) + " already exists in " +
                                              (folder.empty() ? "/" : folder) + "."));
    parts.push_back(grid(
        "sides", {labelled("new", label("new-label", "New:"),
                           {label("new-side", describe(clash.pasted), LabelStyle::Tabular)}),
                  labelled("there", label("there-label", "Existing:"),
                           {label("there-side", describe(clash.there), LabelStyle::Tabular)})}));
    parts.push_back(std::move(note));
    parts.push_back(
        row("answer", {spacer("gap"), defaultButton("both", "Keep Both", choose(Choice::KeepBoth)),
                       button("replace", "Replace", choose(Choice::Replace)),
                       button("keep", "Cancel", cancel)}));
    height = 136;
  } else {
    width = 700;
    height = 360;
    parts.push_back(paragraph("question", std::to_string(asked.clashes.size()) +
                                              " items already exist in " + into + "."));
    Table table;
    table.columns = {{"name", "Name", fill().atLeast(120)},
                     {"new", "New", fixed(200), false, true},
                     {"there", "Existing", fixed(200), false, true},
                     {"action", "Action", fixed(80)}};
    table.count = asked.clashes.size();
    table.row = [this, describe, &asked](size_t index) {
      TableRow result;
      if (clashing_.empty() || clashing_.front().get() != &asked || index >= asked.clashes.size()) {
        return result;
      }
      const auto &clash = asked.clashes[index];
      // By where it goes in the folder pasted into, since folders are merged.
      auto name = files::within(clash.target, asked.folder) && asked.folder != "/"
                      ? clash.target.substr(asked.folder.size() + 1)
                      : clash.target;
      result.icon = clash.pasted.folder ? Icon::Folder : Icon::File;
      result.cells = {std::move(name), describe(clash.pasted), describe(clash.there),
                      nameOf(asked.choices[index])};
      result.identity = clash.target;
      return result;
    };
    table.selected = asked.row.bind();
    table.selection = asked.rows.bind();
    table.contents = "clashes";
    auto list = ui::table("clashes", std::move(table));
    list.label = "Items that already exist";
    list.height = fill();
    parts.push_back(std::move(list));
    auto choose = [&](std::string key, const char *title, Choice choice) {
      return button(std::move(key), title, {owner_.token(), [this, choice] {
                                              auto &asked = *clashing_.front();
                                              for (auto index : asked.rows.get()) {
                                                asked.choices[index] = choice;
                                              }
                                            }});
    };
    note.width = fill();
    parts.push_back(
        row("choices",
            {label("selected", "Selected items:"), choose("replace", "Replace", Choice::Replace),
             choose("both", "Keep Both", Choice::KeepBoth), choose("skip", "Skip", Choice::Skip)}));
    parts.push_back(row("answer", {std::move(note),
                                   defaultButton("continue", asked.files.cut ? "Move" : "Copy",
                                                 {owner_.token(), [this] { answer(); }}),
                                   button("keep", "Cancel", cancel)}));
  }
  auto result =
      dialog("clash", asked.clashes.size() == 1 ? "File Already Exists" : "Files Already Exist",
             column("confirm", std::move(parts)), width, height, cancel);
  result.focus = true;
  result.escape = true;
  if (asked.clashes.size() > 1) {
    result.focusOn = "clashes";
  }
  return result;
}

void Organizer::answer() {
  auto asked = std::move(clashing_.front());
  clashing_.pop_front();
  Choices choices;
  for (size_t index = 0; index < asked->clashes.size(); ++index) {
    choices[asked->clashes[index].target] = asked->choices[index];
  }
  start(std::move(asked->files), std::move(asked->folder), asked->pasted, std::move(choices),
        std::move(asked->places));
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
  host_.perform([this, files = std::move(files), folder = std::move(folder), pasted] {
    return weigh(files, folder, pasted);
  });
}

base::Async<bool> Organizer::weigh(FileList files, std::string folder, bool pasted) {
  auto places = co_await trashPlaces(executor_);
  if (!running_) {
    co_return false;
  }
  // On the thread that is not held up by a long copy.
  edits_.clashes(files, folder, places,
                 [this, files, folder, pasted, places](std::vector<Clash> clashes) {
                   if (clashes.empty()) {
                     start(files, folder, pasted, {}, places);
                     return;
                   }
                   auto asking = std::make_unique<Clashing>();
                   asking->files = files;
                   asking->folder = folder;
                   asking->pasted = pasted;
                   asking->places = places;
                   asking->choices.assign(clashes.size(), Choice::KeepBoth);
                   std::set<size_t> all;
                   for (size_t index = 0; index < clashes.size(); ++index) {
                     all.insert(all.end(), index);
                   }
                   asking->row.set(0);
                   asking->rows.set(std::move(all));
                   asking->clashes = std::move(clashes);
                   clashing_.push_back(std::move(asking));
                   host_.invalidate();
                 });
  co_return true;
}

void Organizer::start(FileList files, std::string folder, bool pasted, Choices choices,
                      TrashPlaces places) {
  auto into = leaf(folder);
  auto what = named(files.paths) + " to " + (into.empty() ? folder : into);
  auto past = (files.cut ? "Move of " : "Copy of ") + named(files.paths);
  auto moved = files;
  began((files.cut ? "Moving " : "Copying ") + what, (files.cut ? "Moved " : "Copied ") + what,
        transfers_.paste(std::move(moved), std::move(folder), std::move(choices), std::move(places),
                         [this, files = std::move(files), pasted, past](Operations::Result done) {
                           if (pasted && files.cut && done.ok()) {
                             held(std::nullopt);
                             host_.perform([this, files] { return clearClipboard(files); });
                           }
                           did(past, std::move(done.steps));
                           ended(done);
                         }));
}

void Organizer::did(std::string what, std::vector<Step> steps) {
  if (steps.empty()) {
    return;
  }
  // What was undone cannot be done again over what has been done since.
  undone_.clear();
  done_.push_back({std::move(what), std::move(steps)});
  if (done_.size() > kMostUndone) {
    done_.erase(done_.begin());
  }
}

void Organizer::undo(bool again) {
  auto &from = again ? undone_ : done_;
  if (from.empty() || undoing_ || busy()) {
    return;
  }
  undoing_ = std::move(from.back());
  from.pop_back();
  redoing_ = again;
  host_.perform([this] { return weighUndo(); });
}

base::Async<bool> Organizer::weighUndo() {
  auto places = co_await trashPlaces(executor_);
  if (!running_) {
    co_return false;
  }
  undoPlaces_ = places;
  std::vector<std::string> added;
  for (const auto &step : undoing_->steps) {
    if (step.kind == Step::Kind::Added) {
      added.push_back(step.to);
    }
  }
  edits_.untrashable(std::move(added), std::move(places), true,
                     [this](std::vector<std::string> lost) {
                       if (lost.empty()) {
                         startUndo();
                       } else if (!deleting_.empty()) {
                         leaveUndone();
                       } else {
                         deleting_ = std::move(lost);
                         deletingFolders_ = false;
                         deletingToUndo_ = true;
                         host_.invalidate();
                       }
                     });
  co_return true;
}

void Organizer::startUndo() {
  auto what = within(undoing_->what);
  began((redoing_ ? "Redoing " : "Undoing ") + what, (redoing_ ? "Redid " : "Undid ") + what,
        transfers_.undo(undoing_->steps, std::move(undoPlaces_), [this](Operations::Result done) {
          // What could not be undone is left as it is, and what was done before it can be undone.
          if (!done.steps.empty()) {
            (redoing_ ? done_ : undone_).push_back({undoing_->what, std::move(done.steps)});
          } else if (done.canceled) {
            leaveUndone();
          }
          undoing_.reset();
          if (!done.made.empty()) {
            browser_.reveal(done.made.front());
          }
          ended(done);
        }));
}

void Organizer::leaveUndone() {
  (redoing_ ? undone_ : done_).push_back(std::move(*undoing_));
  undoing_.reset();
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
  if (changed_) {
    changed_();
  }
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

void Organizer::remove(bool permanently) { remove(browser_.selectedPaths(), permanently); }

void Organizer::remove(std::vector<std::string> paths, bool permanently) {
  if (paths.empty() || asking()) {
    return;
  }
  if (!permanently) {
    host_.perform([this, paths = std::move(paths)] { return weighRemoval(paths); });
    return;
  }
  bool folders = std::ranges::any_of(paths, [this](const std::string &path) {
    auto shown = std::ranges::find(browser_.shown(), path, &Item::path);
    return shown != browser_.shown().end() && shown->folder;
  });
  erase(std::move(paths), folders);
}

void Organizer::erase(std::vector<std::string> paths, bool folders) {
  if (paths.empty() || asking()) {
    return;
  }
  deletingFolders_ = folders;
  deletingToUndo_ = false;
  deleting_ = std::move(paths);
}

base::Async<bool> Organizer::weighRemoval(std::vector<std::string> paths) {
  auto places = co_await trashPlaces(executor_);
  if (!running_) {
    co_return false;
  }
  edits_.untrashable(paths, places, false, [this, paths, places](std::vector<std::string> lost) {
    if (!lost.empty()) {
      remove(paths, true);
      host_.invalidate();
      return;
    }
    auto what = named(paths);
    began("Deleting " + what, "Deleted " + what,
          transfers_.trash(paths, places, [this, what](Operations::Result done) {
            did("Delete of " + what, std::move(done.steps));
            ended(done);
          }));
  });
  co_return true;
}

void Organizer::putBack(const std::vector<Trashed> &items) {
  if (items.empty()) {
    return;
  }
  std::vector<Step> steps;
  std::vector<std::string> paths;
  for (const auto &item : items) {
    steps.push_back({Step::Kind::Trashed, item.from, item.held});
    paths.push_back(item.from);
  }
  auto what = named(paths);
  began("Putting back " + what, "Put back " + what,
        transfers_.undo(std::move(steps), {}, [this, what](Operations::Result done) {
          did("Put Back of " + what, std::move(done.steps));
          ended(done);
        }));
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
    edits_.makeFolder(namingAt_, typed, [this](Operations::Result done) {
      did("New Folder", done.steps);
      made(done);
    });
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
  edits_.rename(path, typed, [this, was = leaf(path)](Operations::Result done) {
    did("Rename of " + was, done.steps);
    made(done);
  });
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

void Organizer::removeAsked() {
  auto paths = std::exchange(deleting_, {});
  if (deletingToUndo_) {
    startUndo();
    return;
  }
  auto what = named(paths);
  began("Deleting " + what, "Deleted " + what,
        transfers_.remove(std::move(paths), [this](Operations::Result done) { ended(done); }));
}
} // namespace desktop::ui::files
