#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <keyboard.capnp.h>
#include <locale/locale.h>
#include <settings/state.h>
#include <string>
#include <ui/appearance.h>
#include <ui/files/browser.h>
#include <ui/files/listing.h>
#include <ui/files/operations.h>
#include <ui/host.h>
#include <ui/launcher/menu.h>
#include <unistd.h>

// The Files application: a window browsing folders. See apps/files/README.md.
namespace desktop {
namespace {
class Files {
  // Counts a coroutine of this application's, so stopping waits for it.
  struct Work {
    Files &owner;
    explicit Work(Files &owner) : owner(owner) { ++owner.work_; }
    ~Work() {
      --owner.work_;
      owner.stopIfIdle();
    }
  };

public:
  Files(base::Executor &executor, std::string start, bool smoke)
      : executor_(executor), start_(std::move(start)), smoke_(smoke),
        browser_({.load =
                      [this](std::string path, uint64_t request) {
                        ui::files::load(executor_, host, browser_, lifetime_, std::move(path),
                                        request);
                      },
                  .opened =
                      [this](const ui::files::Entry &entry) {
                        browser_.report("No application opens " + entry.name + " yet.");
                      },
                  .selected = [this] { titled(); },
                  .shown = [this](const std::string &folder) { folders_.follow(browser_, folder); },
                  .outline = true,
                  .outlined = [this] { folders_.outline(browser_); },
                  .menu = [this] { return contextMenu(); },
                  .resized = [this] { saveWidths(); }}),
        host(
            executor, [this] { return view(); }, fonts_, pictures_, appearance_.current().colors,
            hostOptions()),
        menu_(executor, host.window(), appearance_.current(),
              {.program = "Files", .idle = [this] { stopIfIdle(); }}) {}

  int result = 0;

  base::Task start() {
    Work held(*this);
    auto opened = co_await host.window().open("Files");
    if (!running_) {
      co_return;
    }
    if (!opened) {
      fail("Could not open a window.");
      co_return;
    }
    if (!fonts_.open(appearance_.current())) {
      fail("Could not load the window's font.");
      co_return;
    }
    appearance_.follow(executor_, [this] {
      if (running_) {
        fonts_.restyle(appearance_.current());
        menu_.restyle();
        host.invalidate();
      }
    });
    browser_.showHidden(settings_.showHidden());
    settings_.follow(executor_, [this] {
      if (running_) {
        browser_.showHidden(settings_.showHidden());
        menu_.setRoot(menu());
        host.invalidate();
      }
    });
    // Names sort, and sizes and times are written, as the region settings have it.
    region_ = std::make_unique<locale::Follower>(executor_, [this] {
      if (running_) {
        browser_.conventions(region_->locale());
        host.invalidate();
      }
    });
    browser_.conventions(region_->locale());
    menu_.setRoot(menu());
    loadWidths();
    if (!host.start()) {
      co_return;
    }
    if (const auto *table = host.tree().find("files")) {
      host.tree().focusOn(table->id);
    }
    browser_.go(start_);
    host.perform([this] { return readClipboard(); });
  }

  void stop() {
    running_ = false;
    lifetime_.cancel();
    operations_.stop();
    folders_.stop();
    menu_.stop();
    // Following the settings keeps a directory watch waiting.
    region_.reset();
    host.stop();
    stopIfIdle();
  }
  void close() { host.close(); }
  bool drained() const { return work_ == 0 && host.idle() && menu_.idle() && !operations_.busy(); }

private:
  ui::WindowHost::Options hostOptions() {
    ui::WindowHost::Options options;
    options.name = "Files";
    options.padding = 4;
    options.tooltips = true;
    // The window's menu, and the keys the browser answers that its controls do not.
    options.intercept = [this](const window::Event &event) {
      if (menu_.accept(event)) {
        return true;
      }
      if (shortcuts_.accept(browser_, host.tree(), event) || fileKey(event)) {
        host.invalidate();
        return true;
      }
      // Another window may have changed the clipboard while this one was not focused.
      if (event.kind == window::Input::kFocused) {
        host.perform([this] { return readClipboard(); });
      }
      return false;
    };
    options.ended = [this](ui::WindowHost::End end) {
      if (end != ui::WindowHost::End::Closed) {
        result = 1;
      }
      stop();
    };
    options.idle = [this] { stopIfIdle(); };
    // A smoke test ends once the first folder has been listed and drawn, failing if it could not
    // be.
    options.presented = [this] {
      if (smoke_ && !browser_.loading()) {
        result = browser_.folder().empty() ? 1 : 0;
        stop();
      }
    };
    return options;
  }

  // The window's menu: going back, forward and up, listing again, and whether hidden files show.
  ui::launcher::Item menu() {
    ui::launcher::Item root;
    root.kind = ui::launcher::Item::Kind::kMenu;
    auto action = [&](std::string name, std::string identity, std::string shortcut,
                      std::function<void()> run) {
      ui::launcher::Item item;
      item.name = std::move(name);
      item.identity = std::move(identity);
      item.shortcut = std::move(shortcut);
      item.run = [this, run = std::move(run)] {
        run();
        host.invalidate();
      };
      root.children.push_back(std::move(item));
    };
    action("Back", "back", "Alt+Left", [this] { browser_.back(); });
    action("Forward", "forward", "Alt+Right", [this] { browser_.forward(); });
    action("Up", "up", "Alt+Up", [this] { browser_.up(); });
    action("Refresh", "refresh", "F5", [this] { browser_.refresh(); });
    bool shown = settings_.showHidden();
    action(shown ? "Hide Hidden Files" : "Show Hidden Files", "hidden", "",
           [this, shown] { settings_.setShowHidden(!shown); });
    root.children.back().keywords = {"dot", "hidden", "show", "hide"};
    return root;
  }

  // The browser, and the question deleting asks.
  ui::Element view() {
    auto root = browser_.view("browser", lifetime_);
    if (!deleting_.empty()) {
      auto cancel = ui::Action{lifetime_.token(), [this] { deleting_.clear(); }};
      auto question =
          ui::paragraph("question", "Delete " + ui::files::leaf(deleting_) +
                                        (deletingFolder_ ? " and everything in it" : "") +
                                        "? It is removed at once and cannot be restored.");
      auto buttons =
          ui::row("answer",
                  {ui::spacer("gap"),
                   ui::defaultButton("delete", "Delete", {lifetime_.token(), [this] { remove(); }}),
                   ui::button("keep", "Cancel", cancel)});
      auto confirm = ui::dialog("delete", deletingFolder_ ? "Delete Folder" : "Delete File",
                                ui::column("confirm", {std::move(question), std::move(buttons)}),
                                380, 96, cancel);
      confirm.focus = true;
      confirm.escape = true;
      root.popups.push_back(std::move(confirm));
    }
    return root;
  }

  // The table's context menu: cutting, copying and deleting the selected entry, and pasting beside
  // it, or into it when it is a folder.
  std::vector<ui::Element> contextMenu() {
    const auto *item = browser_.selection();
    auto act = [this](std::function<void()> run) {
      return ui::Action{lifetime_.token(), [this, run = std::move(run)] {
                          run();
                          host.invalidate();
                        }};
    };
    auto beside = pasteFolder();
    std::vector<ui::Element> items = {ui::menuItem("cut", "Cut", act([this] { cut(true); }),
                                                   item != nullptr, ui::MenuMark::None, "Super+X"),
                                      ui::menuItem("copy", "Copy", act([this] { cut(false); }),
                                                   item != nullptr, ui::MenuMark::None, "Super+C"),
                                      ui::menuItem("paste", "Paste",
                                                   act([this, beside] { paste(beside); }),
                                                   canPaste_, ui::MenuMark::None, "Super+V")};
    if (item && item->folder) {
      items.push_back(ui::menuItem("paste-into", "Paste Into Folder",
                                   act([this, into = item->path] { paste(into); }), canPaste_));
    }
    items.push_back(ui::separator("gap"));
    items.push_back(ui::menuItem("delete", "Delete", act([this] { confirmDelete(); }),
                                 item != nullptr, ui::MenuMark::None, "Delete"));
    return items;
  }

  // Super+X, Super+C and Super+V, and Delete, while the table has focus.
  bool fileKey(const window::Event &event) {
    if (!ui::names(host.tree().focus(), "files") || !deleting_.empty()) {
      return false;
    }
    switch (event.kind) {
    case window::Input::kCut:
      cut(true);
      return true;
    case window::Input::kCopy:
      cut(false);
      return true;
    case window::Input::kPaste:
      paste(pasteFolder());
      return true;
    case window::Input::kKey:
      if (static_cast<::Key>(event.key) == ::Key::DELETE &&
          event.keyAction == static_cast<uint8_t>(::KeyAction::PRESS)) {
        confirmDelete();
        return true;
      }
      return false;
    default:
      return false;
    }
  }

  // Where a paste goes without a folder named: the folder holding the selection, which in an
  // outline may be one opened beneath the folder shown.
  std::string pasteFolder() const {
    const auto *item = browser_.selection();
    return item ? ui::files::parent(item->path) : browser_.folder();
  }

  // Puts the selected entry on the clipboard, to be moved or copied by a paste.
  void cut(bool moving) {
    const auto *item = browser_.selection();
    if (!item) {
      return;
    }
    ui::files::FileList files{moving, {item->path}};
    host.perform([this, files = std::move(files)] { return writeClipboard(files); });
  }
  base::Async<bool> writeClipboard(ui::files::FileList files) {
    if (!co_await host.window().writeClipboard(ui::files::clipboardItems(files))) {
      if (running_) {
        browser_.report("The clipboard did not take " + ui::files::leaf(files.paths.front()) + ".");
      }
      co_return false;
    }
    if (running_) {
      held(std::move(files));
    }
    co_return true;
  }
  // Learns what files the clipboard holds, for whether Paste is offered and which rows are dimmed.
  base::Async<bool> readClipboard() {
    std::string data;
    if (!co_await host.window().readClipboard(ui::files::kClipboardFiles, data) || !running_) {
      co_return false;
    }
    held(ui::files::parseClipboard(data));
    co_return true;
  }
  void held(std::optional<ui::files::FileList> files) {
    canPaste_ = files.has_value();
    std::set<std::string> dimmed;
    if (files && files->cut) {
      dimmed.insert(files->paths.begin(), files->paths.end());
    }
    browser_.dim(std::move(dimmed));
  }

  // Pastes what the clipboard holds into a folder: moves files cut, and copies files copied.
  void paste(std::string folder) {
    host.perform([this, folder = std::move(folder)] { return pasteInto(folder); });
  }
  base::Async<bool> pasteInto(std::string folder) {
    std::string data;
    if (!co_await host.window().readClipboard(ui::files::kClipboardFiles, data) || !running_) {
      co_return false;
    }
    auto files = ui::files::parseClipboard(data);
    held(files);
    if (!files) {
      browser_.report("The clipboard holds no files to paste.");
      co_return true;
    }
    auto named = files->paths.size() == 1 ? ui::files::leaf(files->paths.front())
                                          : std::to_string(files->paths.size()) + " items";
    browser_.busy((files->cut ? "Moving " : "Copying ") + named + "...");
    operations_.paste(*files, folder, [this, files = *files](ui::files::Operations::Result done) {
      browser_.busy({});
      if (!done.ok()) {
        browser_.report(done.failure);
      }
      // Files cut are pasted once: what the clipboard held goes, unless something else is there.
      if (files.cut && done.ok()) {
        held(std::nullopt);
        host.perform([this, files] { return clearClipboard(files); });
      }
      browser_.refresh();
      host.invalidate();
    });
    co_return true;
  }
  base::Async<bool> clearClipboard(ui::files::FileList files) {
    std::string data;
    if (!co_await host.window().readClipboard(ui::files::kClipboardFiles, data) || !running_) {
      co_return false;
    }
    auto holding = ui::files::parseClipboard(data);
    if (!holding || holding->cut != files.cut || holding->paths != files.paths) {
      co_return false;
    }
    co_return co_await host.window().writeClipboard(std::vector<window::ClipboardItem>{});
  }

  // Asks whether to delete the selected entry, which remove() then does.
  void confirmDelete() {
    if (const auto *item = browser_.selection()) {
      deleting_ = item->path;
      deletingFolder_ = item->folder;
    }
  }
  void remove() {
    auto path = std::exchange(deleting_, {});
    browser_.busy("Deleting " + ui::files::leaf(path) + "...");
    operations_.remove({path}, [this](ui::files::Operations::Result done) {
      browser_.busy({});
      if (!done.ok()) {
        browser_.report(done.failure);
      }
      browser_.refresh();
      host.invalidate();
    });
  }

  // The columns' widths are kept between runs in the program's state.
  static std::string widthsFile() { return settings::state::file("Files", "Columns.json"); }
  void loadWidths() {
    settings::Value value;
    bool missing = false;
    settings::Diagnostic error;
    if (!settings::state::read(widthsFile(), value, missing, error)) {
      if (!missing) {
        base::logError("The column widths were not read: %s", error.format().c_str());
      }
      return;
    }
    if (!value.isObject()) {
      return;
    }
    ui::TableWidths widths;
    for (const auto &[key, width] : value.asObject()) {
      if (width.isInteger()) {
        widths[key] = static_cast<float>(width.asInteger());
      } else if (width.isNumber()) {
        widths[key] = static_cast<float>(width.asNumber());
      }
    }
    browser_.columnWidths(std::move(widths));
  }
  void saveWidths() {
    settings::Value::Object object;
    for (const auto &[key, width] : browser_.columnWidths()) {
      object.emplace_back(key, settings::Value(static_cast<int64_t>(std::lround(width))));
    }
    settings::Diagnostic error;
    if (!settings::state::write(widthsFile(), settings::Value(std::move(object)), error)) {
      base::logError("The column widths were not saved: %s", error.format().c_str());
    }
  }

  // The window is titled with the folder it shows.
  void titled() {
    const auto &folder = browser_.folder();
    if (folder.empty() || folder == title_) {
      return;
    }
    title_ = folder;
    auto name = folder == "/" ? std::string("/") : ui::files::leaf(folder);
    host.perform([this, name = std::move(name)] { return host.window().setTitle(name); });
  }

  void stopIfIdle() {
    if (!running_ && drained()) {
      executor_.stop();
    }
  }
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }

  base::Executor &executor_;
  std::string start_;
  bool smoke_ = false;
  bool running_ = true;
  unsigned work_ = 0;
  std::string title_;
  ui::Lifetime lifetime_;
  // What the host draws with, declared before it so they outlive it.
  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  ui::files::FileSettings settings_;
  std::unique_ptr<locale::Follower> region_;
  ui::files::Shortcuts shortcuts_;
  ui::files::FolderWatch folders_{executor_};
  ui::files::Operations operations_{executor_};
  // Whether the clipboard holds files to paste, and the entry Delete asks about.
  bool canPaste_ = false;
  std::string deleting_;
  bool deletingFolder_ = false;
  ui::files::Browser browser_;

public:
  ui::WindowHost host;

private:
  ui::launcher::ApplicationMenu menu_;
};

// Where the window starts: the folder named on the command line, relative to the working
// directory, or the home folder.
std::string startingFolder(const char *named) {
  std::string base = "/";
  if (char cwd[1024]; getcwd(cwd, sizeof(cwd))) {
    base = cwd;
  }
  if (named) {
    return ui::files::normalize(named, base);
  }
  const char *home = std::getenv("HOME");
  return home && *home ? ui::files::normalize(home, base) : "/Home";
}
} // namespace

int run(int argc, char **argv) {
  bool smoke = false;
  const char *named = nullptr;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else if (!named && argv[i][0] != '-') {
      named = argv[i];
    } else {
      std::fprintf(stderr, "Usage: Files [--smoke] [folder]\n");
      return 1;
    }
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Files application(executor, startingFolder(named), smoke);
  executor.spawn(application.start());
  executor.run();
  application.stop();
  executor.drain();
  application.close();
  if (!application.drained()) {
    base::logError("Files did not drain pending work.");
    return 1;
  }
  return application.result;
}
} // namespace desktop

int main(int argc, char **argv, char **) { return desktop::run(argc, argv); }
