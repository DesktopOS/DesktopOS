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

// Cutting, copying, pasting, deleting and renaming the files a browser shows, and making folders,
// in the window showing it: what the Files application and the file dialogs the Open service draws
// share. Separate from browser.h because it uses the window's clipboard and Operations' thread,
// which the build machine's tests do not have. See library/ui/files.md#cut-copy-paste-and-delete
// and #new-folders-and-renaming.
namespace desktop::ui::files {

// Puts a browser's selected entries on the window's clipboard, pastes what the clipboard holds,
// moves or copies files dropped on the browser, deletes the selection once a person agrees, renames
// an entry and makes a folder with the name a person gives, saying in the browser's status line
// what it is doing and why it stopped short. It offers these as commands and as context menu
// items, and declares the questions they ask. Everything belongs to the executor's thread; stop it
// before the host drains.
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

  // Cut, Copy, Paste, Rename and Delete, on Super+X, Super+C, Super+V, F2 and Delete, enabled
  // while the browser's table has the keyboard (`focused`), and New Folder, on Control+Shift+N,
  // enabled while a folder is shown; none of them while the owner asks something else (`asked`) or
  // this asks something. Cut comes after a separator.
  std::vector<Command> commands(bool focused, bool asked = false);

  // The context menu's items for what the browser has selected: Cut, Copy, Paste, Paste Into
  // Folder for one folder, after a separator Rename for one entry and Delete, and after another New
  // Folder, each showing the keys `commands` gives the command of the same id, as rebound. Without
  // a selection, Paste and New Folder go into the folder shown.
  std::vector<Element> menu(const Commands &commands);

  // The question deleting asks, or the name New Folder and Rename ask for: a dialog to declare over
  // the browser's window while asking().
  bool asking() const { return !deleting_.empty() || naming_ != Naming::None; }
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
  // Asks for the name of a folder to make in pasteFolder(), offering "New Folder", or "New Folder
  // 2" and so on where that is taken, and selects it once made.
  void newFolder();
  // Asks for another name for the one entry selected, offering its name with all but the extension
  // selected, and selects it once renamed.
  void rename();
  // Takes the name the question has, as its Create or Rename button does: refuses one that is
  // empty, holds a slash, is "." or "..", or that something else in the folder has already,
  // ignoring case as volumes do, with why in the question.
  void name();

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
  // What a question about a name is for: none, a folder to make, or an entry to rename.
  enum class Naming : uint8_t { None, Folder, Rename };

  base::Async<bool> writeClipboard(FileList files);
  base::Async<bool> readHeld();
  base::Async<bool> pasteInto(std::string folder);
  base::Async<bool> clearClipboard(FileList files);
  void held(std::optional<FileList> files);
  void remove();
  Popup namingQuestion();
  // Whether something in `folder` other than `except` has the name, ignoring case.
  bool taken(const std::string &folder, std::string_view name, std::string_view except = {}) const;
  // Says what the request did, and selects what it made in the browser once it is listed.
  void made(Operations::Result done);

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
  // What a question about a name is for, the folder a new one goes in or the path renamed, the
  // name typed, what of it the field starts with selected, and why it was not taken.
  Naming naming_ = Naming::None;
  std::string namingAt_;
  State<std::string> name_{std::string()};
  FieldOptions::Selected nameSelected_;
  std::string nameRefused_;
};
} // namespace desktop::ui::files
