#include "shares.h"
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <locale/locale.h>
#include <open.rpc.h>
#include <open/intent.h>
#include <settings/opening.h>
#include <settings/registry.h>
#include <settings/state.h>
#include <settings/watcher.h>
#include <string>
#include <ui/appearance.h>
#include <ui/files/browser.h>
#include <ui/files/listing.h>
#include <ui/files/operations.h>
#include <ui/files/preview.h>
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
                  .opened = [this](const ui::files::Item &item) { openFile(item.path); },
                  .selected =
                      [this] {
                        titled();
                        preview_.follow(browser_.selection());
                      },
                  .shown =
                      [this](const std::string &folder) {
                        folders_.follow(browser_, folder);
                        // Which folders are shares matters in /Volumes and below.
                        if ((folder == "/") || ui::files::within(folder, "/Volumes")) {
                          shares_.refresh();
                        }
                      },
                  .outline = true,
                  .multiple = true,
                  .outlined = [this] { folders_.outline(browser_); },
                  .menu = [this] { return contextMenu(); },
                  .resized = [this] { saveWidths(); },
                  .drag = true,
                  .dropped =
                      [this](ui::files::FileList files, std::string folder) {
                        transfer(std::move(files), std::move(folder));
                      },
                  .icon =
                      [this](const ui::files::Item &item) {
                        return shares_.isShare(item.path) ? ui::Icon::Share : ui::Icon::None;
                      }}),
        host(
            executor, [this] { return view(); }, fonts_, pictures_, appearance_.current().colors,
            hostOptions()),
        menu_(executor, host.window(), commands_, appearance_.current(),
              {.program = "Files", .idle = [this] { stopIfIdle(); }}) {
    commands_.declare([this] { return commands(); });
  }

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
    followShortcuts();
    browser_.showHidden(settings_.showHidden());
    settings_.follow(executor_, [this] {
      if (running_) {
        browser_.showHidden(settings_.showHidden());
        host.invalidate();
      }
    });
    // Names sort, and sizes and times are written, as the region settings have it.
    region_ = std::make_unique<locale::Follower>(executor_, [this] {
      if (running_) {
        browser_.conventions(region_->locale());
        preview_.conventions(region_->locale());
        host.invalidate();
      }
    });
    browser_.conventions(region_->locale());
    preview_.conventions(region_->locale());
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
    previewer_.stop();
    folders_.stop();
    menu_.stop();
    // Following the settings keeps a directory watch waiting.
    region_.reset();
    ownWatcher_.reset();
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
    // The window's menu, Escape for the preview window, which never has the keyboard, and the key
    // the browser answers that is no command's.
    options.intercept = [this](const window::Event &event) {
      if (menu_.accept(event)) {
        return true;
      }
      if (preview_.accept(event)) {
        host.invalidate();
        return true;
      }
      if (shortcuts_.accept(browser_, host.tree(), event)) {
        host.invalidate();
        return true;
      }
      // Another window may have changed the clipboard while this one was not focused.
      if (event.kind == window::Input::kFocused) {
        host.perform([this] { return readClipboard(); });
      }
      return false;
    };
    options.commands = &commands_;
    options.ended = [this](ui::WindowHost::End end) {
      if (end != ui::WindowHost::End::Closed) {
        result = 1;
      }
      stop();
    };
    options.idle = [this] { stopIfIdle(); };
    // A relative path sent from the address bar with Super+O is in the folder shown.
    options.plumbFolder = [this] { return browser_.folder(); };
    options.plumbed = [this](SystemCallError status) {
      if (status == SystemCallError::kNotFound) {
        browser_.report("Nothing opens that.");
      } else if ((status != SystemCallError::kSuccess) && (status != SystemCallError::kCanceled)) {
        browser_.report("Could not open that.");
      }
      host.invalidate();
    };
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

  // The window's commands: the browser's going back, forward and up and listing again; previewing
  // the selected entry, and cutting, copying, pasting and deleting the selected entries while the
  // table has focus, as its context menu does; and whether hidden files show. See
  // apps/files/README.md#commands.
  std::vector<ui::Command> commands() {
    auto commands = ui::files::commands(browser_);
    bool files = ui::names(host.tree().focus(), "files") && deleting_.empty() && !choosing_;
    bool selected = files && !browser_.selectedPaths().empty();
    commands.push_back(preview_.command(browser_, files));
    commands.back().separated = true;
    auto chord = [](std::string_view text) { return ui::Chord::parse(text).value_or(ui::Chord()); };
    commands.push_back({.id = "cut",
                        .title = "Cut",
                        .separated = true,
                        .keywords = {"move", "clipboard"},
                        .chord = ui::Chord::request('x'),
                        .enabled = selected,
                        .run = [this] { cut(true); }});
    commands.push_back({.id = "copy",
                        .title = "Copy",
                        .keywords = {"clipboard", "duplicate"},
                        .chord = ui::Chord::request('c'),
                        .enabled = selected,
                        .run = [this] { cut(false); }});
    commands.push_back({.id = "paste",
                        .title = "Paste",
                        .keywords = {"clipboard"},
                        .chord = ui::Chord::request('v'),
                        .enabled = files && canPaste_,
                        .run = [this] { paste(pasteFolder()); }});
    commands.push_back({.id = "delete",
                        .title = "Delete",
                        .keywords = {"remove", "erase"},
                        .chord = chord("Delete"),
                        .enabled = selected,
                        .run = [this] { confirmDelete(); }});
    commands.push_back({.id = "connect",
                        .title = "Connect to Server\u2026",
                        .separated = true,
                        .keywords = {"smb", "share", "network", "server", "mount", "nas"},
                        .chord = chord("Ctrl+K"),
                        .enabled = !shares_.asking(),
                        .run = [this] { shares_.ask(); }});
    auto disconnecting = disconnectable();
    commands.push_back({.id = "disconnect",
                        .title = "Disconnect",
                        .keywords = {"smb", "share", "network", "unmount", "eject"},
                        .enabled = disconnecting.has_value(),
                        .run = [this, disconnecting] {
                          if (disconnecting) {
                            shares_.disconnect(*disconnecting);
                          }
                        }});
    bool shown = settings_.showHidden();
    commands.push_back({.id = "hidden",
                        .title = "Show Hidden Files",
                        .separated = true,
                        .keywords = {"dot", "hidden", "show", "hide"},
                        .checked = shown,
                        .run = [this, shown] { settings_.setShowHidden(!shown); }});
    return commands;
  }

  // The keys the application's own settings give its commands (apps/files/README.md#commands),
  // followed while the window is open.
  void followShortcuts() {
    settings::Diagnostic error;
    own_ = settings::domain::openApplication(error);
    if (!own_) {
      base::logWarning("Files' settings could not be read: %s.", error.format().c_str());
      return;
    }
    ui::rebind(commands_, own_.get(), "Files");
    own_->subscribe("", [this](std::string_view, const settings::Value *, const settings::Value *) {
      if (running_) {
        ui::rebind(commands_, own_.get(), "Files");
        host.invalidate();
      }
    });
    ownWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *own_, settings::Roots{}, "apps.files", [](const settings::Diagnostic &failure) {
          base::logWarning("Files' settings were not reloaded: %s.", failure.format().c_str());
        });
  }

  // The keys a command has now, as a context menu row shows them.
  std::string keys(std::string_view id) const {
    const auto *command = commands_.find(id);
    return command ? commands_.chord(*command).text() : std::string();
  }

  // The browser, the window previewing its selection, the question deleting asks, and the choice
  // of an application to open a file with.
  ui::Element view() {
    auto root = browser_.view("browser", lifetime_);
    if (preview_.ready()) {
      root.popups.push_back(preview_.popup(lifetime_));
    }
    if (choosing_) {
      root.popups.push_back(openWithDialog());
    }
    if (shares_.asking()) {
      root.popups.push_back(shares_.dialog());
    }
    if (!deleting_.empty()) {
      auto cancel = ui::Action{lifetime_.token(), [this] { deleting_.clear(); }};
      bool one = deleting_.size() == 1;
      auto question = ui::paragraph(
          "question",
          one ? "Delete " + ui::files::leaf(deleting_.front()) +
                    (deletingFolders_ ? " and everything in it" : "") +
                    "? It is removed at once and cannot be restored."
              : "Delete these " + std::to_string(deleting_.size()) + " items" +
                    (deletingFolders_ ? ", and everything in the folders among them" : "") +
                    "? They are removed at once and cannot be restored.");
      auto buttons =
          ui::row("answer",
                  {ui::spacer("gap"),
                   ui::defaultButton("delete", "Delete", {lifetime_.token(), [this] { remove(); }}),
                   ui::button("keep", "Cancel", cancel)});
      auto title = !one ? "Delete Items" : deletingFolders_ ? "Delete Folder" : "Delete File";
      auto confirm = ui::dialog("delete", title,
                                ui::column("confirm", {std::move(question), std::move(buttons)}),
                                380, 96, cancel);
      confirm.focus = true;
      confirm.escape = true;
      root.popups.push_back(std::move(confirm));
    }
    return root;
  }

  // The table's context menu: opening the selected entry, with the application chosen for it or
  // another, previewing it, cutting, copying and deleting it, and pasting beside it, or into it
  // when it is a folder. With several selected, it offers only previewing the one pressed, and
  // cutting, copying, pasting and deleting them all.
  std::vector<ui::Element> contextMenu() {
    const auto *item = browser_.selection();
    bool many = browser_.selectedItems().size() > 1;
    auto act = [this](std::function<void()> run) {
      return ui::Action{lifetime_.token(), [this, run = std::move(run)] {
                          run();
                          host.invalidate();
                        }};
    };
    auto beside = pasteFolder();
    std::vector<ui::Element> items;
    if (item && !many) {
      items.push_back(ui::menuItem("open", "Open",
                                   act([this, path = item->path, folder = item->folder] {
                                     if (folder) {
                                       browser_.go(path);
                                     } else {
                                       openFile(path);
                                     }
                                   }),
                                   true, ui::MenuMark::None, "Enter"));
      if (!item->folder) {
        items.push_back(ui::menuItem("open-with", "Open With\u2026",
                                     act([this, path = item->path] { chooseApplication(path); })));
      }
    }
    if (item) {
      items.push_back(ui::menuItem("preview", "Preview",
                                   act([this] { preview_.show(browser_.selection()); }), true,
                                   ui::MenuMark::None, keys("preview")));
      items.push_back(ui::separator("opening"));
    }
    items.push_back(ui::menuItem("cut", "Cut", act([this] { cut(true); }), item != nullptr,
                                 ui::MenuMark::None, keys("cut")));
    items.push_back(ui::menuItem("copy", "Copy", act([this] { cut(false); }), item != nullptr,
                                 ui::MenuMark::None, keys("copy")));
    items.push_back(ui::menuItem("paste", "Paste", act([this, beside] { paste(beside); }),
                                 canPaste_, ui::MenuMark::None, keys("paste")));
    if (item && item->folder && !many) {
      items.push_back(ui::menuItem("paste-into", "Paste Into Folder",
                                   act([this, into = item->path] { paste(into); }), canPaste_));
    }
    items.push_back(ui::separator("gap"));
    items.push_back(ui::menuItem("delete", "Delete", act([this] { confirmDelete(); }),
                                 item != nullptr, ui::MenuMark::None, keys("delete")));
    if (item && !many && shares_.isShare(item->path)) {
      items.push_back(ui::separator("share"));
      items.push_back(ui::menuItem("disconnect", "Disconnect",
                                   act([this, path = item->path] { shares_.disconnect(path); })));
    }
    return items;
  }

  // The share Disconnect disconnects: the one selected, or the one the folder shown is on.
  std::optional<std::string> disconnectable() const {
    if (const auto *item = browser_.selection(); item && shares_.isShare(item->path)) {
      return item->path;
    }
    return shares_.shareOf(browser_.folder());
  }

  // Shows a share once Connect to Server connected it, and leaves one disconnected.
  void connected(const std::string &target) {
    browser_.go(target);
    host.invalidate();
  }
  void disconnected(const std::string &target, const std::string &failure) {
    if (!failure.empty()) {
      browser_.report(failure);
    } else if (ui::files::within(browser_.folder(), target)) {
      browser_.go("/Volumes");
    } else {
      browser_.refresh();
    }
    host.invalidate();
  }

  // Opens a file through the Open service, with the application the person chose for its type or
  // the one the system would choose, or with `application`, as Handler.application names one. The
  // application may change the file where this window could. See services/open.md#handlers.
  void openFile(std::string path, std::string application = {}) {
    host.perform([this, path = std::move(path), application = std::move(application)] {
      return openWith(path, application);
    });
  }
  base::Async<bool> openWith(std::string path, std::string application) {
    auto named = ui::files::leaf(path);
    auto opened = co_await base::openService(executor_, "open");
    if (!opened.ok()) {
      base::logError("The Open service is unavailable (%ld).", static_cast<long>(opened.status()));
      if (running_) {
        browser_.report("Could not open " + named + ".");
      }
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.filesRequest();
    auto files = request.initFiles(1);
    files[0].setPath(path.c_str());
    files[0].setWrite(::access(path.c_str(), W_OK) == 0);
    request.setApplication(application.c_str());
    auto answer = co_await request.send();
    transport.stop();
    if (!running_) {
      co_return false;
    }
    if (answer.status() == SystemCallError::kNotFound) {
      browser_.report("No application opens " + named + ".");
    } else if (!answer.ok() && (answer.status() != SystemCallError::kCanceled)) {
      browser_.report("Could not open " + named + ".");
      base::logError("Could not open %s (%ld).", path.c_str(), static_cast<long>(answer.status()));
    }
    co_return true;
  }

  // Asks which applications open a file, and shows them to choose from.
  void chooseApplication(std::string path) {
    host.perform([this, path = std::move(path)] { return askHandlers(path); });
  }
  base::Async<bool> askHandlers(std::string path) {
    auto named = ui::files::leaf(path);
    auto opened = co_await base::openService(executor_, "open");
    if (!opened.ok()) {
      if (running_) {
        browser_.report("Could not find what opens " + named + ".");
      }
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.handlersRequest();
    request.initFiles(1).set(0, path.c_str());
    auto answer = co_await request.send();
    transport.stop();
    if (!running_) {
      co_return false;
    }
    if (!answer.ok()) {
      browser_.report(answer.status() == SystemCallError::kNotFound
                          ? named + " is not there."
                          : "Could not find what opens " + named + ".");
      co_return true;
    }
    auto handlers = answer.results().getHandlers();
    if (handlers.size() == 0) {
      browser_.report("No application opens " + named + ".");
      co_return true;
    }
    choosing_ = std::make_unique<Choosing>();
    choosing_->path = path;
    choosing_->type = answer.results().getType().cStr();
    choosing_->description = answer.results().getDescription().cStr();
    for (auto handler : handlers) {
      choosing_->handlers.push_back({handler.getApplication().cStr(), handler.getName().cStr()});
    }
    choosing_->application.set(choosing_->handlers.front().application);
    host.invalidate();
    co_return true;
  }

  // The applications that open the file, the one it would open with chosen, and whether to keep
  // the choice for every file of its type.
  ui::Popup openWithDialog() {
    auto cancel = ui::Action{lifetime_.token(), [this] { choosing_.reset(); }};
    std::vector<ui::Element> rows;
    rows.push_back(ui::paragraph("about", "Open " + ui::files::leaf(choosing_->path) + " (" +
                                              choosing_->description + ") with:"));
    for (size_t index = 0; index < choosing_->handlers.size(); ++index) {
      const auto &handler = choosing_->handlers[index];
      rows.push_back(ui::radioButton("application-" + std::to_string(index), handler.name,
                                     handler.application, choosing_->application.bind()));
    }
    rows.push_back(
        ui::checkbox("always", "Always use it for this type of file", choosing_->always.bind()));
    rows.push_back(ui::row(
        "answer", {ui::spacer("gap"),
                   ui::defaultButton("open", "Open", {lifetime_.token(), [this] { openChosen(); }}),
                   ui::button("keep", "Cancel", cancel)}));
    // The question, a row for each application, the check box and the buttons, with a line to spare
    // for a name long enough to wrap the question.
    auto height = 100 + 22 * static_cast<float>(choosing_->handlers.size());
    auto dialog = ui::dialog("open-with", "Open With", ui::column("choices", std::move(rows)), 380,
                             height, cancel);
    dialog.focus = true;
    dialog.escape = true;
    return dialog;
  }
  void openChosen() {
    auto choosing = std::move(choosing_);
    auto application = choosing->application.get();
    if (choosing->always.get()) {
      std::string error;
      if (!settings::opening::choose(settings::opening::kTypes, choosing->type, application,
                                     error)) {
        base::logError("The choice of %s for %s was not kept: %s", application.c_str(),
                       choosing->type.c_str(), error.c_str());
        browser_.report("The choice was not kept.");
      }
    }
    openFile(choosing->path, application);
  }

  // Where a paste goes without a folder named: the folder holding the selection, which in an
  // outline may be one opened beneath the folder shown.
  std::string pasteFolder() const {
    const auto *item = browser_.selection();
    return item ? ui::files::parent(item->path) : browser_.folder();
  }

  // Puts the selected entries on the clipboard, to be moved or copied by a paste.
  void cut(bool moving) {
    auto paths = browser_.selectedPaths();
    if (paths.empty()) {
      return;
    }
    ui::files::FileList files{moving, std::move(paths)};
    host.perform([this, files = std::move(files)] { return writeClipboard(files); });
  }
  base::Async<bool> writeClipboard(ui::files::FileList files) {
    if (!co_await host.window().writeClipboard(ui::files::clipboardItems(files))) {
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
    transfer(std::move(*files), std::move(folder), true);
    co_return true;
  }

  // Moves files cut, or dragged and dropped to be moved, into a folder, or copies them, saying so
  // in the status line meanwhile. Files cut from the clipboard are pasted once: what it held goes,
  // unless something else is there by then.
  void transfer(ui::files::FileList files, std::string folder, bool pasted = false) {
    browser_.busy((files.cut ? "Moving " : "Copying ") + named(files.paths) + "...");
    auto moved = files;
    operations_.paste(std::move(moved), std::move(folder),
                      [this, files = std::move(files), pasted](ui::files::Operations::Result done) {
                        browser_.busy({});
                        if (!done.ok()) {
                          browser_.report(done.failure);
                        }
                        if (pasted && files.cut && done.ok()) {
                          held(std::nullopt);
                          host.perform([this, files] { return clearClipboard(files); });
                        }
                        browser_.refresh();
                        host.invalidate();
                      });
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

  // A file's name, or how many there are when there are more than one, as the status line says
  // what is done to them.
  static std::string named(const std::vector<std::string> &paths) {
    return paths.size() == 1 ? ui::files::leaf(paths.front())
                             : std::to_string(paths.size()) + " items";
  }

  // Asks whether to delete the selected entries, which remove() then does.
  void confirmDelete() {
    deleting_ = browser_.selectedPaths();
    deletingFolders_ = 0;
    for (const auto *item : browser_.selectedItems()) {
      if (item->folder) {
        ++deletingFolders_;
      }
    }
  }
  void remove() {
    auto paths = std::exchange(deleting_, {});
    browser_.busy("Deleting " + named(paths) + "...");
    operations_.remove(std::move(paths), [this](ui::files::Operations::Result done) {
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
  // The application's own domain, apps.files, which holds its commands' keys.
  std::unique_ptr<settings::Store> own_;
  std::unique_ptr<settings::Watcher> ownWatcher_;
  std::unique_ptr<locale::Follower> region_;
  ui::files::Shortcuts shortcuts_;
  ui::files::FolderWatch folders_{executor_};
  ui::files::Operations operations_{executor_};
  // Decodes the pictures the preview window shows, in a helper rather than here.
  ui::files::Previewer previewer_{executor_};
  // Whether the clipboard holds files to paste, and the entry Delete asks about.
  bool canPaste_ = false;
  // What Delete asks to delete, and how many folders are among the entries selected.
  std::vector<std::string> deleting_;
  size_t deletingFolders_ = 0;
  // The file Open With is choosing an application for, while its dialog is shown.
  struct Choosing {
    struct Handler {
      std::string application;
      std::string name;
    };
    std::string path;
    std::string type;
    std::string description;
    std::vector<Handler> handlers;
    ui::State<std::string> application{""};
    ui::State<bool> always{false};
  };
  std::unique_ptr<Choosing> choosing_;
  ui::files::Browser browser_;
  ui::files::PreviewWindow preview_{
      {.decode =
           [this](std::string path, ui::files::Decoding decoding, uint64_t request) {
             ui::files::decode(previewer_, host, preview_.pane(), lifetime_, std::move(path),
                               decoding, request);
           },
       .stop = [this] { previewer_.stop(); },
       .ask =
           [this](uint64_t request, ui::files::Asking asking) {
             ui::files::ask(previewer_, host, preview_.pane(), lifetime_, request, asking);
           }}};
  ui::Commands commands_;

public:
  ui::WindowHost host;

private:
  ui::launcher::ApplicationMenu menu_;
  files::Shares shares_{
      executor_,
      host,
      lifetime_,
      {.changed = [this] { host.invalidate(); },
       .connected = [this](const std::string &target) { connected(target); },
       .disconnected = [this](const std::string &target,
                              const std::string &failure) { disconnected(target, failure); }}};
};

// Where the window starts: the folder or file it was opened with, the folder named on the command
// line, relative to the working directory, or the home folder. A file is shown selected in its
// folder.
std::string startingFolder(const char *named) {
  if (auto intent = open::takeIntent(); intent && !intent->files.empty()) {
    return intent->files.front().path;
  }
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
