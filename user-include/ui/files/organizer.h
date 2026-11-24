#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <cstddef>
#include <optional>
#include <string>
#include <ui/commands.h>
#include <ui/controls.h>
#include <ui/files/browser.h>
#include <ui/files/operations.h>
#include <vector>

namespace desktop::window {
struct Event;
}

namespace desktop::ui {
class WindowHost;
}

// Cutting, copying, pasting and deleting the files a browser shows, in the window showing it: what
// the Files application and the file dialogs the Open service draws share. Separate from browser.h
// because it uses the window's clipboard and Operations' thread, which the build machine's tests do
// not have. See library/ui/files.md#cut-copy-paste-and-delete.
namespace desktop::ui::files {

// Puts a browser's selected entries on the window's clipboard, pastes what the clipboard holds,
// moves or copies files dropped on the browser, and deletes the selection once a person agrees,
// saying in the browser's status line what it is doing and why it stopped short. It offers these
// as commands and as context menu items, and declares the question deleting asks. Everything
// belongs to the executor's thread; stop it before the host drains.
class Export Organizer {
public:
  // `host` shows `browser`, and both outlive this. `owner` guards the actions it declares. Neither
  // the host nor the browser is used before readClipboard or an action.
  Organizer(base::Executor &executor, WindowHost &host, Browser &browser, const Lifetime &owner);
  Organizer(const Organizer &) = delete;
  Organizer &operator=(const Organizer &) = delete;

  // Learns what files the clipboard holds, for whether Paste is offered and which rows are dimmed
  // as cut: once the window shows, and again each time it is focused, which observe() sees in the
  // host's intercept.
  void readClipboard();
  void observe(const window::Event &event);

  // Cut, Copy, Paste and Delete, on Super+X, Super+C, Super+V and Delete, enabled while
  // `focused`, which the owner says while the browser's table has the keyboard and nothing else is
  // being asked. Cut comes after a separator.
  std::vector<Command> commands(bool focused);

  // The context menu's items for what the browser has selected: Cut, Copy, Paste, Paste Into
  // Folder for one folder, and after a separator Delete, each showing the keys `commands` gives
  // the command of the same id, as rebound. Without a selection, Paste goes into the folder shown.
  std::vector<Element> menu(const Commands &commands);

  // The question Delete asks, a dialog to declare over the browser's window while asking().
  bool asking() const { return !deleting_.empty(); }
  Popup question();

  // Puts the selected entries on the clipboard, to be moved, or copied, by a paste.
  void cut(bool moving);
  // Pastes what the clipboard holds into a folder: moves files cut, and copies files copied.
  void paste(std::string folder);
  // Where a paste goes without a folder named: the folder holding the selection, which in an
  // outline may be one opened beneath the folder shown, or the folder shown.
  std::string pasteFolder() const;
  // Moves files into a folder, or copies them, as a drop on the browser asks (Options::dropped).
  // Files `pasted` from the clipboard as cut leave it, unless something else is there by then.
  void transfer(FileList files, std::string folder, bool pasted = false);
  // Asks whether to delete the selected entries.
  void confirmDelete();

  // Whether a paste or delete is under way or waiting.
  bool busy() const { return operations_.busy(); }
  // Ends the request under way between one file and the next, as Operations::stop does, and
  // without holding up the executor's thread meanwhile, as Operations::finish does.
  void stop() {
    running_ = false;
    operations_.stop();
  }
  base::Async<bool> finish() {
    running_ = false;
    return operations_.finish();
  }

private:
  base::Async<bool> writeClipboard(FileList files);
  base::Async<bool> readHeld();
  base::Async<bool> pasteInto(std::string folder);
  base::Async<bool> clearClipboard(FileList files);
  void held(std::optional<FileList> files);
  void remove();

  WindowHost &host_;
  Browser &browser_;
  const Lifetime &owner_;
  Operations operations_;
  bool running_ = true;
  // Whether the clipboard holds files to paste.
  bool canPaste_ = false;
  // What Delete asks to delete, and how many folders are among the entries selected.
  std::vector<std::string> deleting_;
  size_t deletingFolders_ = 0;
};
} // namespace desktop::ui::files
