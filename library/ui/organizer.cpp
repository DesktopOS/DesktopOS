#include <ui/files/organizer.h>
#include <ui/host.h>
#include <utility>
#include <window/window.h>

// Cutting, copying, pasting and deleting a browser's files in the window showing it. See
// library/ui/files.md#cut-copy-paste-and-delete.
namespace desktop::ui::files {
namespace {
// A file's name, or how many there are when there are more than one, as the status line says what
// is done to them.
std::string named(const std::vector<std::string> &paths) {
  return paths.size() == 1 ? leaf(paths.front()) : std::to_string(paths.size()) + " items";
}
} // namespace

Organizer::Organizer(base::Executor &executor, WindowHost &host, Browser &browser,
                     const Lifetime &owner)
    : host_(host), browser_(browser), owner_(owner), operations_(executor) {}

void Organizer::readClipboard() {
  host_.perform([this] { return readHeld(); });
}

void Organizer::observe(const window::Event &event) {
  // Another window may have changed the clipboard while this one was not focused.
  if (event.kind == window::Input::kFocused) {
    readClipboard();
  }
}

std::vector<Command> Organizer::commands(bool focused) {
  bool selected = focused && !asking() && !browser_.selectedPaths().empty();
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
                      .enabled = focused && !asking() && canPaste_,
                      .run = [this] { paste(pasteFolder()); }});
  commands.push_back({.id = "delete",
                      .title = "Delete",
                      .keywords = {"remove", "erase"},
                      .chord = Chord::parse("Delete").value_or(Chord()),
                      .enabled = selected,
                      .run = [this] { confirmDelete(); }});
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
  items.push_back(menuItem("delete", "Delete", act([this] { confirmDelete(); }), item != nullptr,
                           MenuMark::None, keys("delete")));
  return items;
}

Popup Organizer::question() {
  auto cancel = Action{owner_.token(), [this] { deleting_.clear(); }};
  bool one = deleting_.size() == 1;
  auto asked = paragraph(
      "question", one ? "Delete " + leaf(deleting_.front()) +
                            (deletingFolders_ ? " and everything in it" : "") +
                            "? It is removed at once and cannot be restored."
                      : "Delete these " + std::to_string(deleting_.size()) + " items" +
                            (deletingFolders_ ? ", and everything in the folders among them" : "") +
                            "? They are removed at once and cannot be restored.");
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
      browser_.report("The clipboard did not take " + named(files.paths) + ".");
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
  browser_.busy((files.cut ? "Moving " : "Copying ") + named(files.paths) + "...");
  auto moved = files;
  operations_.paste(std::move(moved), std::move(folder),
                    [this, files = std::move(files), pasted](Operations::Result done) {
                      browser_.busy({});
                      if (!done.ok()) {
                        browser_.report(done.failure);
                      }
                      if (pasted && files.cut && done.ok()) {
                        held(std::nullopt);
                        host_.perform([this, files] { return clearClipboard(files); });
                      }
                      browser_.refresh();
                      host_.invalidate();
                    });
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

void Organizer::remove() {
  auto paths = std::exchange(deleting_, {});
  browser_.busy("Deleting " + named(paths) + "...");
  operations_.remove(std::move(paths), [this](Operations::Result done) {
    browser_.busy({});
    if (!done.ok()) {
      browser_.report(done.failure);
    }
    browser_.refresh();
    host_.invalidate();
  });
}
} // namespace desktop::ui::files
