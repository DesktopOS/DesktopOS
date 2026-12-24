#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/timer.h>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <ui/commands.h>
#include <ui/controls.h>
#include <ui/files/browser.h>
#include <ui/files/notice.h>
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
// what it is doing, and in a notice and the window's status how far it has come and what failed. It
// offers these as
// commands and as context menu items, and declares the questions they ask. Everything belongs to
// the executor's thread; stop it before the host drains.
class Export Organizer {
public:
  // `host` shows `browser`, and both outlive this. `owner` guards the actions it declares. `status`
  // takes the window's status (services/status.md), for a window that can have one, which a dialog
  // cannot. Neither the host nor the browser is used before readClipboard or an action.
  Organizer(base::Executor &executor, WindowHost &host, Browser &browser, const Lifetime &owner,
            std::function<void(window::Status)> status = {});
  Organizer(const Organizer &) = delete;
  Organizer &operator=(const Organizer &) = delete;

  // Learns what files the clipboard holds, for whether Paste is offered and which rows are dimmed
  // as cut: once the window shows, and again each time it is focused, which observe() sees in the
  // host's intercept, with whether a person has looked at what ended.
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

  // The question deleting or mayClose asks, or the name New Folder and Rename ask for: a dialog to
  // declare over the browser's window while asking().
  bool asking() const { return close_ || !deleting_.empty() || naming_ != Naming::None; }
  Popup question();

  // What has failed, until it is closed, and once a paste or delete has run for a couple of
  // seconds, how far it has come, with a button to cancel it: an element to declare beside the
  // browser's table (Browser::Options::notice), or nothing while there is neither. The window goes
  // on taking input as usual. See library/ui/files.md#progress-and-errors.
  std::optional<Element> notice();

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

  // Whether the window may close now. While a paste or delete is under way it may not, and this
  // asks whether to stop it instead, running `close` once a person agrees. The question goes away
  // if what is under way ends first. The owner rebuilds its declaration.
  bool mayClose(std::function<void()> close);

  // Whether anything is under way or waiting.
  bool busy() const { return transfers_.busy() || edits_.busy(); }
  // Cancels what is under way and waits for it, as Operations::stop does, and without holding up
  // the executor's thread meanwhile, as Operations::finish does.
  void stop();
  base::Async<bool> finish();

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
  Popup closingQuestion();
  // A paste or delete was asked for, or ended.
  void began(std::string title, std::string finished, std::shared_ptr<Operations::Job> job);
  void ended(const Operations::Result &done);
  // Looks at how far the one under way has come until none is.
  base::Async<bool> follow();
  // Says in the status line what is under way, unless the notice does.
  void say();
  // What the notice shows being done, if it is shown.
  std::optional<Notice::Doing> doing() const;
  // Says in the window's status what the notice shows being done, or what ended since a person last
  // looked.
  void tell();
  // Gives the table the keyboard back from a button of the notice.
  void returnFocus();
  // Whether something in `folder` other than `except` has the name, ignoring case.
  bool taken(const std::string &folder, std::string_view name, std::string_view except = {}) const;
  // Selects what the request made in the browser once it is listed, or adds why it did not to the
  // notice.
  void made(Operations::Result done);

  base::Executor &executor_;
  WindowHost &host_;
  Browser &browser_;
  const Lifetime &owner_;
  // Pastes and deletes, one after another, and apart from them renaming and making folders, which
  // do not wait for a long copy.
  Operations transfers_, edits_;
  bool running_ = true;

  // The pastes and deletes asked for and not yet ended, the first under way; how far that one had
  // come when last looked at; and whether the notice shows it, which it goes on doing for those
  // that follow.
  struct UnderWay {
    std::string title;    // "Copying 3 items to Documents"
    std::string finished; // "Copied 3 items to Documents"
    std::shared_ptr<Operations::Job> job;
  };
  std::deque<UnderWay> underWay_;
  Progress progress_;
  bool showing_ = false;
  bool following_ = false;
  base::Timer timer_ = base::Timer::create();
  // What the status line says of renaming or making a folder while it is under way.
  std::string editing_;
  // What failed, until the notice is closed.
  Failures failures_;
  // For the window's status: where it goes, whether a person is looking at the window, and what
  // ended since one last did, of which only what the notice showed is said to have finished.
  std::function<void(window::Status)> status_;
  bool looking_ = false;
  std::vector<std::string> finished_;
  Failures unseen_;
  // Whether the clipboard holds files to paste.
  bool canPaste_ = false;
  // Closes the window, while asking whether to stop what is under way to do it.
  std::function<void()> close_;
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
