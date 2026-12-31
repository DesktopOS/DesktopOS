#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/pathwatch.h>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <ui/commands.h>
#include <ui/controls.h>
#include <ui/files/browser.h>
#include <ui/files/dialog.h>
#include <vector>

namespace desktop::settings {
class Store;
class Watcher;
} // namespace desktop::settings

namespace desktop::window {
struct Event;
}

// What a Browser needs from the running system: listing folders, the `system.files` settings, and
// the keys a browser answers. Separate from browser.h because these use the system's services,
// which the build machine's tests do not have. See library/ui/files.md.
namespace desktop::ui {
class WindowHost;
}

namespace desktop::ui::files {

// Lists a folder from this process's root. A symbolic link to a folder is listed as a folder. Each
// entry's type is the one its name gives it (applications::Types::describe); no file is read.
Export base::Async<Listing> list(base::Executor &executor, std::string path);

// Lists `path` as a host's asynchronous work, so the host draws the listing when it arrives, and
// gives it to the browser's listed() unless `owner` has been canceled, and then how much room its
// volume has to room() where it is the folder shown. For Browser::Options::load.
Export void load(base::Executor &executor, WindowHost &host, Browser &browser,
                 const Lifetime &owner, std::string path, uint64_t request);

// The `system.files` settings, which the Files application and the file dialogs share: whether
// names beginning with a dot are shown. Missing or unreadable settings leave the schema's defaults,
// which show them. The store and its watcher belong to the thread that constructs this.
class Export FileSettings {
public:
  FileSettings();
  ~FileSettings();
  FileSettings(const FileSettings &) = delete;
  FileSettings &operator=(const FileSettings &) = delete;

  bool showHidden() const;

  // Saves whether hidden files are shown in the user's settings, which every program following
  // them hears. False, logging why, if it could not be saved.
  bool setShowHidden(bool shown);

  // Calls `changed` on the executor's thread each time the saved settings change, until this is
  // destroyed.
  void follow(base::Executor &executor, std::function<void()> changed);

private:
  std::unique_ptr<settings::Store> store_;
  // Declared after the store so it is destroyed first.
  std::unique_ptr<settings::Watcher> watcher_;
};

// A browser's commands, for the window it is in (library/ui/commands.md): Back, Forward and Up,
// each enabled while the browser can go there; Refresh, which lists the folder again and looks
// again for what is sought; Search (Browser::narrow), whether it looks in files (Browser::contents)
// and Show in Folder, for something found; and in a Sort By submenu, what the entries are sorted
// by.
Export std::vector<Command> commands(Browser &browser);

// The keys a browser answers that are no command's: Backspace outside a text field goes up, as Up
// does; and while the search field is open, Escape closes it, and Down in it moves to the entries.
// For a window host's intercept, before the host sees the event.
class Export Shortcuts {
public:
  // Whether the event was one of these keys, which the caller then consumes.
  bool accept(Browser &browser, Tree &tree, const window::Event &event);

private:
  bool leftAlt_ = false, rightAlt_ = false;
};

// Lists a browser's folder again whenever a name in it changes, through Directory.watch, so the
// browser follows what other programs do there, and does the same for each folder opened beneath
// it in an outline. Its owner calls follow() with each folder the browser shows
// (Browser::Options::shown), and outline() each time the folders opened change
// (Browser::Options::outlined). Changes close together are listed once, kSettle microseconds after
// the last. Owned by the executor's thread; stop or destroy it before the executor drains.
class Export FolderWatch {
public:
  static constexpr uint64_t kSettle = 200000;

  explicit FolderWatch(base::Executor &executor) : executor_(executor) {}
  void follow(Browser &browser, const std::string &folder);
  void outline(Browser &browser);
  void stop() {
    watch_.reset();
    opened_.clear();
  }

private:
  base::Executor &executor_;
  std::unique_ptr<vfs::PathWatch> watch_;
  std::map<std::string, std::unique_ptr<vfs::PathWatch>> opened_;
};

// An open, save or Choose Folder dialog the system shows over the owner's window: the Open service
// draws a FileDialog in a dialog of that window, in its own process, and the owner hears the path
// chosen once this program can reach it. A file chosen goes on the application's recent documents,
// which Open.recent gives again in a later run, and a folder chosen it sees whenever it starts. The
// program sees nothing of the folders browsed. Waiting is the host's work, so
// the host is not idle while a dialog is shown; the owner cancels it when stopping, before draining
// the host. See library/ui/files.md#dialogs and services/open.md#the-powerbox.
class Export SystemFileDialog {
public:
  struct Chosen {
    std::string path;
  };

  struct Request {
    FileDialog::Mode mode = FileDialog::Mode::Open;
    std::string title; // Its caption; "Open", "Save As" or "Choose Folder" when empty.

    // Where it starts, as FileDialog::Request's does, and the name a Save starts with.
    std::string path;
    std::string name;
    std::vector<Filter> filters;

    // For a Folder, whether the program may change what is in it as well as read it.
    bool write = false;

    // For a Folder, the application it is chosen for, as Open.choose's `application` names one,
    // rather than this program: only the Settings window's Privacy page may ask.
    std::string application;

    // Hears the file chosen, which the program can now reach: to read for Open, for Save to write
    // or make, where the person agreed to replace one that exists, and for Folder as `write` asks.
    std::function<void(Chosen)> chosen;

    // Hears the dialog closed without a choice, or failing to show without a `failed` to hear it.
    // Optional.
    std::function<void()> canceled;

    // Hears that the file chosen was not given after all, as a file on a boot partition the person
    // did not allow the program to change (services/open.md#the-powerbox), in place of
    // `canceled`. Optional.
    std::function<void()> refused;

    // Hears why the dialog could not be shown, or what was chosen not given, in place of
    // `canceled`. Optional.
    std::function<void(SystemCallError)> failed;
  };

  SystemFileDialog(base::Executor &executor, WindowHost &host);
  ~SystemFileDialog();
  SystemFileDialog(const SystemFileDialog &) = delete;
  SystemFileDialog &operator=(const SystemFileDialog &) = delete;

  // Shows a dialog for a request, closing any shown.
  void show(Request request);
  bool shown() const { return shown_; }

  // Closes it without a choice, as Cancel does.
  void cancel();

private:
  struct Asking;
  base::Async<bool> ask(std::shared_ptr<Asking> asking);

  base::Executor &executor_;
  WindowHost &host_;
  std::shared_ptr<Asking> asking_;
  bool shown_ = false;
};
} // namespace desktop::ui::files
