#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/timer.h>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <ui/commands.h>
#include <ui/controls.h>
#include <ui/files/browser.h>
#include <ui/files/notice.h>
#include <ui/files/operations.h>
#include <ui/files/renaming.h>
#include <ui/files/trash.h>
#include <vector>

namespace desktop::window {
struct Event;
}

namespace desktop::ui {
class WindowHost;
}

// Cutting, copying, pasting, deleting and renaming the files a browser shows, making folders, and
// undoing these, in the window showing it: what the Files application and the file dialogs the Open
// service draws share. Separate from browser.h because it uses the window's clipboard and
// Operations' thread, which the build machine's tests do not have. See
// library/ui/files.md#cut-copy-paste-and-delete, #undo and #new-folders-and-renaming.
namespace desktop::ui::files {

// Puts a browser's selected entries on the window's clipboard, pastes what the clipboard holds,
// moves or copies files dropped on the browser, moves the selection to the Trash or deletes it for
// good once a person agrees, renames an entry and makes a folder, whose names the browser edits,
// and undoes and redoes these, saying in the browser's status line what it is doing, and in a
// notice and the window's status how far it has come and what failed. It offers these as commands
// and as context menu items, and declares the questions they ask. Everything belongs to the
// executor's thread; stop it before the host drains.
class Export Organizer {
public:
  // `host` shows `browser`, and both outlive this. `owner` guards the actions it declares. `status`
  // takes the window's status (services/status.md), for a window that can have one, which a dialog
  // cannot, `changed` hears each request end, as the browser's folder is listed again, and
  // `deleting` what is about to be deleted for good, on another thread (Operations). Neither the
  // host nor the browser is used before readClipboard or an action.
  Organizer(base::Executor &executor, WindowHost &host, Browser &browser, const Lifetime &owner,
            std::function<void(window::Status)> status = {}, std::function<void()> changed = {},
            std::function<void(const std::string &path)> deleting = {});
  Organizer(const Organizer &) = delete;
  Organizer &operator=(const Organizer &) = delete;

  // Learns what files the clipboard holds, for whether Paste is offered and which rows are dimmed
  // as cut: once the window shows, and again each time it is focused, which observe() sees in the
  // host's intercept, with whether a person has looked at what ended.
  void readClipboard();
  void observe(const window::Event &event);

  // Undo and Redo, on Super+Z and Super+Shift+Z, naming what they do, enabled while no text is
  // being edited (`free`), and not while the owner asks something else (`asked`), this asks
  // something, or a request is under way. Undo comes after a separator.
  std::vector<Command> history(bool free, bool asked = false);

  // Cut, Copy, Paste, Duplicate, Rename, Delete and Delete Permanently, on Super+X, Super+C,
  // Super+V, Super+D, F2, Delete and Shift+Delete, enabled while the browser's table has the
  // keyboard, and New Folder, on Control+Shift+N, enabled while a folder is shown; none of them
  // while something is asked. Cut comes after a separator.
  std::vector<Command> commands(bool focused, bool asked = false);

  // The context menu's items for what the browser has selected: Cut, Copy, Paste, Paste Into
  // Folder for one folder, Duplicate, after a separator Rename and Delete, and after another New
  // Folder, each showing the keys `commands` gives the command of the same id, as rebound. Without
  // a selection, Paste and New Folder go into the folder shown.
  std::vector<Element> menu(const Commands &commands);

  // The question deleting for good, undoing, pasting where names are taken, renaming several or
  // mayClose asks: a dialog to declare over the browser's window while asking().
  bool asking() const { return close_ || renaming_ || !deleting_.empty() || !clashing_.empty(); }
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
  // Copies each selected entry beside itself, under a copy name.
  void duplicate();
  // Moves files into a folder, or copies them, as a drop on the browser asks (Options::dropped).
  // Files `pasted` from the clipboard as cut leave it, unless something else is there by then.
  void transfer(FileList files, std::string folder, bool pasted = false);
  // Moves the selected entries to the Trash, or asks whether to delete them for good where there is
  // none, or when `permanently` is asked for. As they begin to go, the entry in the next row is
  // selected (Browser::leave).
  void remove(bool permanently);
  // The same for `paths`, whatever is selected.
  void remove(std::vector<std::string> paths, bool permanently);
  // Asks whether to delete `paths` for good. `folders` is whether folders are among them.
  void erase(std::vector<std::string> paths, bool folders);
  // Puts back what was moved to the Trash, by where each is there and where it was.
  void putBack(const std::vector<Trashed> &items);

  // Undoes the last request that changed something, or with `again` does what was last undone
  // again. Asks first when that deletes files for good, where there is no Trash. The window
  // remembers its own requests alone, while it is open.
  void undo(bool again = false);
  // Makes a folder in pasteFolder(), named "New Folder", or "New Folder 2" and so on where that is
  // taken, and then has the browser edit its name. Closes the browser's search field first.
  void newFolder();
  // Has the browser edit the name of the one entry selected, or asks what to call several.
  void rename();
  // Gives the entry at `path` the name typed in place of its own, as Browser::Options::renamed
  // asks, and selects it once renamed. Answers why the name is refused: it is empty, holds a slash,
  // is "." or "..", or is one something else in the folder has already, ignoring case as volumes
  // do.
  std::string rename(const std::string &path, const std::string &name);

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
  base::Async<bool> writeClipboard(FileList files);
  base::Async<bool> readHeld();
  base::Async<bool> pasteInto(std::string folder);
  base::Async<bool> clearClipboard(FileList files);
  void held(std::optional<FileList> files);

  // A paste or drop whose files' names are taken: what is asked about each, and which rows of the
  // table asking it are selected.
  struct Clashing {
    FileList files;
    std::string folder;
    bool pasted = false;
    TrashPlaces places;
    std::vector<Clash> clashes;
    std::vector<Choice> choices;
    State<std::optional<size_t>> row{std::nullopt};
    State<std::set<size_t>> rows{std::set<size_t>()};
  };
  // Finds what clashes before a transfer, and then starts it or asks.
  base::Async<bool> weigh(FileList files, std::string folder, bool pasted);
  void start(FileList files, std::string folder, bool pasted, Choices choices, TrashPlaces places);
  void answer();

  // Something the window did that can be undone, or undid that can be done again, as its command
  // names it: "Move of 3 items".
  struct Past {
    std::string what;
    std::vector<Step> steps;
  };
  void did(std::string what, std::vector<Step> steps);
  base::Async<bool> weighUndo();
  void startUndo();
  void leaveUndone();
  base::Async<bool> weighRemoval(std::vector<std::string> paths);

  // Deletes for good what a person was asked about, and renames what they were.
  void removeAsked();
  void renameAsked();
  Popup clashQuestion();
  Popup deletingQuestion();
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
  // Has the browser show what a request left: its folders listed again, and what a search found
  // without what has gone and with what is there now.
  void settle(const Operations::Result &done);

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
  std::function<void()> changed_;
  bool looking_ = false;
  std::vector<std::string> finished_;
  Failures unseen_;
  // Whether the clipboard holds files to paste.
  bool canPaste_ = false;
  // Closes the window, while asking whether to stop what is under way to do it.
  std::function<void()> close_;
  // What a person is asked about deleting for good, whether folders are among it, and whether it is
  // undoing, or redoing, that would.
  std::vector<std::string> deleting_;
  bool deletingFolders_ = false;
  // What was last asked to go to the Trash, until it is known whether it can, so that asking again
  // meanwhile, as a key held down does, asks once.
  std::vector<std::string> weighing_;
  bool deletingToUndo_ = false;
  // What several entries are to be called, while a person is asked.
  std::unique_ptr<Renaming> renaming_;
  // The pastes whose names clash, the first asked about.
  std::deque<std::unique_ptr<Clashing>> clashing_;
  // What can be undone and done again, the last at the end; and what is being weighed or undone,
  // whether that is to do it again, and the volumes with a Trash as it was weighed.
  std::vector<Past> done_, undone_;
  std::optional<Past> undoing_;
  bool redoing_ = false;
  TrashPlaces undoPlaces_;
};
} // namespace desktop::ui::files
