#include "shares.h"
#include "sidebar.h"
#include "thumbnails.h"
#include "trashview.h"
#include "volumes.h"
#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/pathwatch.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/vfs.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem.rpc.h>
#include <iterator>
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
#include <ui/files/examine.h>
#include <ui/files/info_window.h>
#include <ui/files/listing.h>
#include <ui/files/organizer.h>
#include <ui/files/preview.h>
#include <ui/files/search.h>
#include <ui/host.h>
#include <ui/input.h>
#include <ui/launcher/menu.h>
#include <unistd.h>
#include <window/media.h>

// The Files application: a window browsing folders. See apps/files/README.md.
namespace desktop {
namespace {
std::string homeFolder() {
  const char *home = std::getenv("HOME");
  return home && *home == '/' ? ui::files::normalize(home) : "/Home";
}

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
        browser_(
            {.load =
                 [this](std::string path, uint64_t request) {
                   ui::files::load(executor_, host, browser_, lifetime_, std::move(path), request);
                 },
             .search = [this](std::optional<ui::files::Query> query,
                              uint64_t request) { search_.look(std::move(query), request); },
             .opened = [this](const ui::files::Item &item) { openFile(item.path); },
             .several = [this](std::vector<ui::files::Item> items) { openAll(std::move(items)); },
             .aside = [this](const std::string &folder) { openAside(folder); },
             .home = homeFolder(),
             .selected =
                 [this] {
                   titled();
                   preview_.follow(browser_.selection());
                   info_.follow(browser_);
                 },
             .shown = [this](const std::string &folder) { folders_.follow(browser_, folder); },
             .outline = true,
             .multiple = true,
             .outlined = [this] { folders_.outline(browser_); },
             .menu = [this] { return contextMenu(); },
             .resized =
                 [this] {
                   if (browser_.viewAs() == ui::files::View::Columns) {
                     saveView();
                   } else {
                     saveWidths();
                   }
                 },
             .views = true,
             .viewed = [this] { viewed(); },
             .sorted = [this] { saveSort(); },
             .drag = true,
             .dropped =
                 [this](ui::files::FileList files, std::string folder) {
                   organizer_.transfer(std::move(files), std::move(folder));
                 },
             .renamed = [this](const std::string &path,
                               const std::string &name) { return organizer_.rename(path, name); },
             .icon =
                 [this](const ui::files::Item &item) {
                   const auto *volume = volumes_.at(item.path);
                   return volume && volume->share ? ui::Icon::Share : ui::Icon::None;
                 },
             .thumbnail = [this](const ui::files::Item &item) { return thumbnails_.of(item); },
             .notice = [this] { return notice(); },
             .beside = [this] { return sidebar(); }}),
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
    followOwnSettings();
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
        info_.conventions(region_->locale());
        trash_.conventions(region_->locale());
        placeVolumes();
      }
    });
    browser_.conventions(region_->locale());
    preview_.conventions(region_->locale());
    info_.conventions(region_->locale());
    trash_.conventions(region_->locale());
    loadLayout();
    if (!host.start()) {
      co_return;
    }
    focusEntries();
    browser_.go(start_);
    organizer_.readClipboard();
    // Which volumes there are is learned now and again each time a name in
    // /Volumes changes.
    volumesWatch_ = std::make_unique<vfs::PathWatch>(
        executor_, "/Volumes", [this] { volumes_.refresh(); }, ui::files::FolderWatch::kSettle,
        vfs::PathWatch::Scope::kContents);
  }

  void stop() {
    running_ = false;
    lifetime_.cancel();
    organizer_.stop();
    trashing_.stop();
    search_.stop();
    trashWatches_.clear();
    previewer_.stop();
    thumbnails_.stop();
    examiner_.stop();
    media_.stop();
    folders_.stop();
    volumesWatch_.reset();
    menu_.stop();
    // Following the settings keeps a directory watch waiting.
    region_.reset();
    ownWatcher_.reset();
    host.stop();
    stopIfIdle();
  }
  void close() { host.close(); }
  bool drained() const {
    return work_ == 0 && host.idle() && menu_.idle() && !organizer_.busy() && !trashing_.busy() &&
           !search_.busy() && !thumbnails_.busy() && !examiner_.busy();
  }

private:
  // Around the window's contents.
  static constexpr float kPadding = 4;
  // The favorites in the application's own settings, apps.files.
  static constexpr const char *kFavorites = "favorites";

  ui::WindowHost::Options hostOptions() {
    ui::WindowHost::Options options;
    options.name = "Files";
    options.padding = kPadding;
    options.tooltips = true;
    // The window's menu, Escape for the preview window, which never has the keyboard, and the key
    // the browser answers that is no command's.
    options.intercept = [this](const window::Event &event) {
      if (menu_.accept(event)) {
        return true;
      }
      // Closing the window would stop a paste or delete under way, so that asks first, unless the
      // computer is stopping.
      if (event.kind == window::Input::kClose && !event.stopping &&
          !organizer_.mayClose([this] { stop(); })) {
        host.invalidate();
        return true;
      }
      // A name or a path being edited takes Escape before the info window does.
      if (preview_.accept(event) || (!host.tree().textTarget() && info_.accept(event))) {
        host.invalidate();
        return true;
      }
      if (sizesIcons(event)) {
        host.invalidate();
        return true;
      }
      if (!trash_.shown() && shortcuts_.accept(browser_, host.tree(), event)) {
        host.invalidate();
        return true;
      }
      organizer_.observe(event);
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
    // A relative path sent from the address bar with Super+Shift+O is in the folder shown.
    options.plumbFolder = [this] { return browser_.folder(); };
    options.plumbed = [this](SystemCallError status) {
      if (status == SystemCallError::kNotFound) {
        browser_.report("No application opens that.");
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
        return;
      }
      wantThumbnails();
    };
    return options;
  }

  // The thumbnails of what the icons view shows, and of what the info window is about.
  void wantThumbnails() {
    std::vector<const ui::files::Item *> wanted;
    if (!trash_.shown()) {
      wanted = browser_.inView(host.tree());
    }
    if (info_.items().size() == 1) {
      wanted.push_back(&info_.items().front());
    }
    thumbnails_.want(wanted);
  }

  // Whether the folder shows as icons, whose size can change.
  bool showsIcons() const {
    return !trash_.shown() && !browser_.seeking() && browser_.viewAs() == ui::files::View::Icons;
  }
  void sizeIcons(int steps) {
    if (browser_.resizeIcons(steps)) {
      saveView();
    }
  }
  // Control with the wheel over the icons, and Super+=, which is Super++ without Shift.
  bool sizesIcons(const window::Event &event) {
    auto pressed = chords_.accept(event);
    if (!showsIcons()) {
      return false;
    }
    if (pressed) {
      static const auto kEquals = ui::Chord::parse("Super+=").value_or(ui::Chord());
      if (pressed->chord != kEquals || commands_.bound(kEquals)) {
        return false;
      }
      sizeIcons(1);
      return true;
    }
    if (!chords_.control()) {
      turned_ = 0;
    }
    if (event.kind != window::Input::kScroll || !chords_.control()) {
      return false;
    }
    const auto *table = host.tree().find(browser_.keyboard());
    if (!table ||
        !table->bounds.contains(static_cast<float>(event.x), static_cast<float>(event.y))) {
      return false;
    }
    // What a touchpad coasts on is left out, so that lifting the fingers ends it.
    if (event.scrollPhase != window::ScrollPhase::kMomentum) {
      turned_ += event.scrollVertical;
      sizeIcons(turned_ / kDetent);
      turned_ %= kDetent;
    }
    return true;
  }

  // Puts the keyboard in the folder shown, or in the Trash.
  void focusEntries() {
    if (const auto *table = host.tree().find(contents())) {
      host.tree().focusOn(table->id);
    }
  }

  // The key of the table of what is shown.
  std::string contents() const {
    return trash_.shown() ? std::string(files::TrashView::kTable) : browser_.keyboard();
  }

  // Keeps the view just chosen for every window opened after, with the keyboard in it.
  void viewed() {
    saveView();
    host.invalidate();
    focusEntries();
  }

  // The window's commands: the browser's going back, forward and up and listing again; the view the
  // folder is shown in; previewing the selected entry, saying what is known of it, and cutting,
  // copying, pasting, renaming and deleting the selected entries while the table has focus, and
  // making a folder, as its context menu does; connecting to and disconnecting from shares, and
  // ejecting disks; and whether hidden files show. While the Trash is shown, putting back and
  // deleting what is selected in it take the place of the folder's. See
  // apps/files/README.md#commands.
  std::vector<ui::Command> commands() {
    auto commands = ui::files::commands(browser_);
    bool table = ui::names(host.tree().focus(), contents());
    bool asked = choosing_ || shares_.asking() || volumes_.asking() || !many_.empty();
    if (trash_.shown()) {
      for (auto &command : commands) {
        command.enabled = command.id == "back" || command.id == "refresh";
        command.run = command.id == "back" ? std::function<void()>([this] { leaveTrash(); })
                                           : [this] { readTrash(); };
      }
    }
    for (size_t index = 0; index < std::size(kViews); ++index) {
      const auto &view = kViews[index];
      commands.push_back(
          {.id = "view-" + std::string(view.name),
           .title = view.title,
           .separated = index == 0,
           .keywords = {"view", "icons", "details", "list", "columns"},
           .chord = ui::Chord::parse("Ctrl+" + std::to_string(index + 1)).value_or(ui::Chord()),
           .enabled = !trash_.shown() && !browser_.seeking(),
           .checked = browser_.viewAs() == view.view,
           .run = [this, view = view.view] {
             browser_.viewAs(view);
             viewed();
           }});
    }
    auto chord = [](std::string_view text) { return ui::Chord::parse(text).value_or(ui::Chord()); };
    const auto size = browser_.iconSize();
    commands.push_back({.id = "larger-icons",
                        .title = "Larger Icons",
                        .keywords = {"zoom", "in", "size", "thumbnails"},
                        .chord = chord("Super++"),
                        .enabled = showsIcons() && size < ui::files::Browser::kIconSizes.back(),
                        .run = [this] { sizeIcons(1); }});
    commands.push_back({.id = "smaller-icons",
                        .title = "Smaller Icons",
                        .keywords = {"zoom", "out", "size", "thumbnails"},
                        .chord = chord("Super+-"),
                        .enabled = showsIcons() && size > ui::files::Browser::kIconSizes.front(),
                        .run = [this] { sizeIcons(-1); }});
    commands.push_back({.id = "trash",
                        .title = "Trash",
                        .separated = true,
                        .keywords = {"deleted", "restore", "recycle", "bin"},
                        .enabled = !trash_.shown(),
                        .run = [this] { visit(std::string(files::Sidebar::kTrash)); }});
    if (trash_.shown()) {
      std::ranges::move(organizer_.history(!host.tree().textTarget(), asked),
                        std::back_inserter(commands));
      bool chosen = table && !asked && !organizer_.asking() && !trash_.selected().empty();
      commands.push_back({.id = "put-back",
                          .title = "Put Back",
                          .separated = true,
                          .keywords = {"restore", "undelete"},
                          .enabled = chosen,
                          .run = [this] { organizer_.putBack(trash_.selected()); }});
      commands.push_back({.id = "delete-permanently",
                          .title = "Delete Permanently\u2026",
                          .keywords = {"remove", "erase"},
                          .chord = chord("Delete"),
                          .enabled = chosen,
                          .run = [this] { erase(trash_.selected()); }});
    } else {
      bool free = !browser_.folder().empty() && !asked && !organizer_.asking();
      commands.push_back({.id = "open-tab",
                          .title = "Open in New Tab",
                          .separated = true,
                          .keywords = {"window", "folder", "duplicate"},
                          .chord = chord("Super+T"),
                          .enabled = free,
                          .run = [this] { openAside(folderMeant()); }});
      commands.push_back({.id = "terminal",
                          .title = "Open Terminal Here",
                          .keywords = {"shell", "console", "command", "zsh"},
                          .chord = chord("Super+Shift+T"),
                          .enabled = free,
                          .run = [this] { openFile(folderMeant(), "Terminal"); }});
      commands.push_back(preview_.command(browser_, table && !asked && !organizer_.asking()));
      commands.push_back(info_.command(browser_, free));
      std::ranges::move(organizer_.history(!host.tree().textTarget(), asked),
                        std::back_inserter(commands));
      std::ranges::move(organizer_.commands(table, asked), std::back_inserter(commands));
      commands.push_back({.id = "copy-path",
                          .title = "Copy Path",
                          .keywords = {"clipboard", "name", "location"},
                          .chord = chord("Super+Shift+C"),
                          .enabled = free,
                          .run = [this] { copyPath(); }});
    }
    commands.push_back(
        {.id = "empty-trash",
         .title = "Empty Trash\u2026",
         .keywords = {"delete", "erase"},
         .enabled = trash_.shown() && !trash_.items().empty() && !asked && !organizer_.asking(),
         .run = [this] { erase(trash_.items()); }});
    commands.push_back({.id = "connect",
                        .title = "Connect to Server\u2026",
                        .separated = true,
                        .keywords = {"smb", "share", "network", "server", "mount", "nas"},
                        .chord = chord("Super+K"),
                        .enabled = !shares_.asking(),
                        .run = [this] { shares_.ask(); }});
    const auto *disconnecting = onVolume(&files::Sidebar::Volume::share);
    commands.push_back({.id = "disconnect",
                        .title = "Disconnect",
                        .keywords = {"smb", "share", "network", "unmount", "eject"},
                        .enabled = disconnecting != nullptr,
                        .run = [this, path = disconnecting ? disconnecting->path : std::string()] {
                          shares_.disconnect(path);
                        }});
    const auto *ejecting = onVolume(&files::Sidebar::Volume::ejectable);
    commands.push_back({.id = "eject",
                        .title = "Eject",
                        .keywords = {"usb", "disk", "remove", "unmount", "unplug"},
                        .enabled = ejecting && !asked,
                        .run = [this, path = ejecting ? ejecting->path : std::string()] {
                          volumes_.eject(path);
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

  // The keys the application's own settings give its commands (apps/files/README.md#commands), and
  // the sidebar's favorites, followed while the window is open.
  void followOwnSettings() {
    settings::Diagnostic error;
    own_ = settings::domain::openApplication(error);
    if (!own_) {
      base::logWarning("Files' settings could not be read: %s.", error.format().c_str());
      return;
    }
    ui::rebind(commands_, own_.get(), "Files");
    readFavorites();
    own_->subscribe("", [this](std::string_view, const settings::Value *, const settings::Value *) {
      if (running_) {
        ui::rebind(commands_, own_.get(), "Files");
        readFavorites();
        host.invalidate();
      }
    });
    ownWatcher_ = std::make_unique<settings::Watcher>(
        executor_, *own_, settings::Roots{}, "apps.files", [](const settings::Diagnostic &failure) {
          base::logWarning("Files' settings were not reloaded: %s.", failure.format().c_str());
        });
  }

  void readFavorites() {
    std::vector<std::string> paths;
    if (const auto *value = own_->get(kFavorites); value && value->isArray()) {
      for (const auto &path : value->asArray()) {
        paths.push_back(path.asString());
      }
    }
    sidebar_.favorites(paths);
  }
  void saveFavorites() {
    host.invalidate();
    if (!own_) {
      return;
    }
    settings::Value::Array paths;
    for (const auto &path : sidebar_.favorites()) {
      paths.emplace_back(path);
    }
    settings::Diagnostic error;
    if (!own_->set(kFavorites, settings::Value(std::move(paths)), error) || !own_->save(error)) {
      base::logError("The favorites were not saved: %s", error.format().c_str());
      browser_.report("Could not save the favorites.");
    }
  }

  // The keys a command has now, as a context menu row shows them.
  std::string keys(std::string_view id) const {
    const auto *command = commands_.find(id);
    return command ? commands_.chord(*command).text() : std::string();
  }

  // The browser, the window previewing its selection, the question deleting asks, and the choice
  // of an application to open a file with.
  ui::Element view() {
    if (auto playback = preview_.pane().media()) {
      media_.report(*playback);
    }
    auto root = trash_.shown() ? trashed("browser") : browser_.view("browser", lifetime_);
    if (preview_.ready()) {
      root.popups.push_back(preview_.popup(lifetime_));
    }
    if (info_.shown()) {
      root.popups.push_back(info_.popup(lifetime_));
    }
    if (choosing_) {
      root.popups.push_back(openWithDialog());
    }
    if (shares_.asking()) {
      root.popups.push_back(shares_.dialog(fonts_.growth()));
    }
    if (volumes_.asking()) {
      root.popups.push_back(volumes_.question());
    }
    if (!many_.empty()) {
      root.popups.push_back(manyQuestion());
    }
    if (organizer_.asking()) {
      root.popups.push_back(organizer_.question());
    }
    return root;
  }

  // Between what is shown and the status line: how far copying files has come, and how ejecting a
  // disk went.
  std::optional<ui::Element> notice() {
    auto ejecting = volumes_.notice();
    auto files = organizer_.notice();
    if (!ejecting || !files) {
      return ejecting ? std::move(ejecting) : std::move(files);
    }
    return ui::column("notices", {std::move(*ejecting), std::move(*files)});
  }

  // The sidebar and its splitter, left of the table.
  std::vector<ui::Element> sidebar() {
    // Inside the window's padding (hostOptions()).
    auto room = static_cast<float>(host.window().configuration().width) - 2 * kPadding;
    // The folder on its way takes the selection once it is listed, or gives it back.
    bool chosen = browser_.loading() || ui::names(host.tree().focus(), "places");
    auto folder = trash_.shown() ? std::string(files::Sidebar::kTrash) : browser_.folder();
    return sidebar_.view(folder, chosen, room, lifetime_);
  }

  // The Trash in place of the folder shown, laid out as the browser lays that out.
  ui::Element trashed(std::string key) {
    auto across = sidebar();
    auto table = trash_.table(lifetime_);
    table.width = ui::fill();
    across.push_back(std::move(table));
    auto body = ui::row("body", std::move(across), {.gap = 0});
    body.height = ui::fill();
    std::vector<ui::Element> parts{trash_.toolbar("toolbar", lifetime_), std::move(body)};
    if (auto said = notice()) {
      parts.push_back(std::move(*said));
    }
    parts.push_back(ui::label("status", trash_.status(), ui::LabelStyle::Secondary));
    return ui::column(std::move(key), std::move(parts));
  }
  void leaveTrash() {
    trash_.show(false);
    titled();
    host.invalidate();
    focusEntries();
  }

  // Lists what is in the Trash, and then measures the folders in it, on a thread apart from the
  // one that moves and deletes files.
  void readTrash() {
    if (running_ && trash_.shown()) {
      host.perform([this] { return listTrash(); });
    }
  }
  base::Async<bool> listTrash() {
    auto places = co_await ui::files::trashPlaces(executor_);
    if (!running_ || !trash_.shown()) {
      co_return false;
    }
    watchTrash(places);
    trashing_.trashed(std::move(places), [this](std::vector<ui::files::Trashed> items) {
      trash_.hold(std::move(items));
      host.invalidate();
      if (auto folders = trash_.unmeasured(); !folders.empty()) {
        std::vector<std::string> paths;
        for (const auto &folder : folders) {
          paths.push_back(folder.held);
        }
        trashing_.measure(std::move(paths), [this](std::map<std::string, uint64_t> sizes) {
          trash_.measured(sizes);
          host.invalidate();
        });
      }
    });
    co_return true;
  }
  // Follows the Trash of each volume, which other windows and programs change too.
  void watchTrash(const ui::files::TrashPlaces &places) {
    std::vector<std::string> folders;
    for (const auto &place : places) {
      folders.push_back(place.folder);
    }
    if (folders == watched_) {
      return;
    }
    watched_ = std::move(folders);
    trashWatches_.clear();
    for (const auto &folder : watched_) {
      trashWatches_.push_back(std::make_unique<vfs::PathWatch>(
          executor_, folder, [this] { readTrash(); }, ui::files::FolderWatch::kSettle,
          vfs::PathWatch::Scope::kContents));
    }
  }
  // Asks whether to delete items in the Trash for good.
  void erase(const files::TrashView::Items &items) {
    std::vector<std::string> paths;
    bool folders = false;
    for (const auto &item : items) {
      paths.push_back(item.held);
      folders = folders || item.folder;
    }
    // Which the question gives the keyboard back to.
    focusEntries();
    organizer_.erase(std::move(paths), folders);
    host.invalidate();
  }
  void placeVolumes() {
    sidebar_.volumes(volumes_.all(), browser_.conventions());
    thumbnails_.keep(volumes_.lasting());
    host.invalidate();
  }
  // Shows a place opened from the sidebar, with the keyboard in its contents.
  void visit(const std::string &path) {
    if (path == files::Sidebar::kTrash) {
      trash_.show(true);
      preview_.close();
      info_.close();
      titled();
      readTrash();
    } else {
      trash_.show(false);
      browser_.go(path);
    }
    host.invalidate();
    focusEntries();
  }
  // Adds the folders among files dropped on the sidebar to the favorites.
  base::Async<bool> addDropped(std::vector<std::string> paths, size_t at) {
    base::Channel rootChannel;
    uint64_t device = 0;
    if (vfs::openRoot(rootChannel, device) != SystemCallError::kSuccess) {
      co_return false;
    }
    base::rpc::Client transport(executor_, std::move(rootChannel), rpc::Directory::kInterfaceId);
    rpc::Directory::Client root(transport);
    transport.start();
    std::vector<std::string> folders;
    for (auto &path : paths) {
      // A walk to the root itself has no path to follow.
      auto folder = path == "/";
      if (!folder) {
        auto walked = co_await vfs::openPath(executor_, root, path, device);
        folder = walked.ok() && walked.directory.valid();
      }
      if (folder) {
        folders.push_back(std::move(path));
      }
    }
    transport.close();
    if (!running_) {
      co_return false;
    }
    if (folders.empty()) {
      browser_.report("Only folders can be favorites.");
      co_return true;
    }
    sidebar_.add(folders, at);
    co_return true;
  }

  // The table's context menu: opening the selected entry, with the application chosen for it or
  // another, or a folder in another tab or a Terminal, previewing it, then cutting, copying and
  // deleting it and pasting beside it, or into it when it is a folder, as the organizer offers,
  // copying its path, keeping the folders selected as favorites, and saying what is known of it.
  // With several selected, it offers previewing the one pressed, and the rest that acts on them
  // all. With nothing selected, it is about the folder shown, and offers what to sort by.
  std::vector<ui::Element> contextMenu() {
    const auto *item = browser_.selection();
    bool many = browser_.selectedItems().size() > 1;
    auto act = [this](std::function<void()> run) {
      return ui::Action{lifetime_.token(), [this, run = std::move(run)] {
                          run();
                          host.invalidate();
                        }};
    };
    std::vector<ui::Element> items;
    auto terminal = [&](const std::string &folder) {
      items.push_back(ui::menuItem("terminal", "Open Terminal Here",
                                   act([this, folder] { openFile(folder, "Terminal"); }),
                                   !folder.empty(), ui::MenuMark::None, keys("terminal")));
    };
    if (item && many) {
      items.push_back(ui::menuItem("open", "Open", act([this] { browser_.open(); }), true,
                                   ui::MenuMark::None, "Enter"));
    }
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
      } else {
        items.push_back(ui::menuItem("open-tab", "Open in New Tab",
                                     act([this, path = item->path] { openAside(path); }), true,
                                     ui::MenuMark::None, keys("open-tab")));
        terminal(item->path);
      }
      if (browser_.seeking()) {
        items.push_back(ui::menuItem("locate", "Show in Folder",
                                     act([this, path = item->path] { browser_.locate(path); }),
                                     true, ui::MenuMark::None, keys("locate")));
      }
    }
    if (item) {
      items.push_back(ui::menuItem("preview", "Preview",
                                   act([this] { preview_.show(browser_.selection()); }), true,
                                   ui::MenuMark::None, keys("preview")));
      items.push_back(ui::separator("opening"));
    }
    std::ranges::move(organizer_.menu(commands_), std::back_inserter(items));
    if (!item) {
      terminal(browser_.folder());
      items.push_back(ui::separator("sorting"));
      for (const auto &command : commands_.all()) {
        if (command.menu == "Sort By" && command.radio) {
          auto mark = command.checked.value_or(false) ? ui::MenuMark::Radio : ui::MenuMark::None;
          items.push_back(ui::menuItem(command.id, "Sort by " + command.title, act(command.run),
                                       command.enabled, mark));
        }
      }
    }
    items.push_back(ui::separator("keeping"));
    items.push_back(ui::menuItem("copy-path", "Copy Path", act([this] { copyPath(); }),
                                 !browser_.folder().empty(), ui::MenuMark::None,
                                 keys("copy-path")));
    std::vector<std::string> folders;
    for (const auto *selected : browser_.selectedItems()) {
      if (selected->folder) {
        folders.push_back(selected->path);
      }
    }
    if (!item && !browser_.folder().empty()) {
      folders.push_back(browser_.folder());
    }
    if (!folders.empty()) {
      bool held =
          std::ranges::all_of(folders, [this](const auto &path) { return sidebar_.holds(path); });
      std::string what = item ? "" : "This Folder ";
      items.push_back(held ? ui::menuItem("remove-favorite", "Remove " + what + "from Favorites",
                                          act([this, folders] { sidebar_.remove(folders); }))
                           : ui::menuItem("add-favorite", "Add " + what + "to Favorites",
                                          act([this, folders] { keep(folders); })));
    }
    if (const auto *volume = item && !many ? volumes_.at(item->path) : nullptr) {
      auto leaving = volumeMenu(*volume);
      if (!leaving.empty()) {
        items.push_back(ui::separator("volume"));
        std::ranges::move(leaving, std::back_inserter(items));
      }
    }
    if (!browser_.folder().empty()) {
      items.push_back(ui::separator("about"));
      items.push_back(ui::menuItem("info", "Info", act([this] { info_.show(browser_); }), true,
                                   ui::MenuMark::None, keys("info")));
    }
    return items;
  }

  // What the context menu of a volume has, in the table as in the sidebar.
  std::vector<ui::Element> volumeMenu(const files::Sidebar::Volume &volume) {
    std::vector<ui::Element> items;
    auto act = [&](void (Files::*leave)(const std::string &)) {
      return ui::Action{lifetime_.token(), [this, leave, path = volume.path] {
                          (this->*leave)(path);
                          host.invalidate();
                        }};
    };
    if (volume.share) {
      items.push_back(ui::menuItem("disconnect", "Disconnect", act(&Files::disconnect)));
    }
    if (volume.ejectable) {
      items.push_back(ui::menuItem("eject", "Eject", act(&Files::eject)));
    }
    return items;
  }
  void disconnect(const std::string &path) { shares_.disconnect(path); }
  void eject(const std::string &path) { volumes_.eject(path); }

  // Adds folders after the last favorite, leaving those already kept where they are.
  void keep(std::vector<std::string> folders) {
    std::erase_if(folders, [this](const std::string &path) { return sidebar_.holds(path); });
    sidebar_.add(folders);
  }

  // The volume of a kind that a command is about, a share for Disconnect and one that can be
  // ejected for Eject: the one selected, or the one the folder shown is on.
  const files::Sidebar::Volume *onVolume(bool files::Sidebar::Volume::*kind) const {
    const auto *item = browser_.selection();
    const auto *chosen = item ? volumes_.at(item->path) : nullptr;
    if (!chosen || !(chosen->*kind)) {
      chosen = volumes_.holding(browser_.folder());
    }
    return chosen && chosen->*kind ? chosen : nullptr;
  }

  // Shows a share once Connect to Server connected it, and leaves one disconnected and a disk
  // ejected.
  void connected(const std::string &target) { visit(target); }
  void disconnected(const std::string &target, const std::string &failure) {
    if (failure.empty()) {
      left(target);
    } else {
      browser_.report(failure);
      host.invalidate();
    }
  }
  void left(const std::string &target) {
    if (ui::files::within(browser_.folder(), target)) {
      browser_.go("/Volumes");
    } else {
      browser_.refresh();
    }
    host.invalidate();
  }

  // The folder a command about one acts on: the one selected, or else the one shown.
  std::string folderMeant() const {
    const auto *item = browser_.selection();
    return item && item->folder && browser_.selectedItems().size() == 1 ? item->path
                                                                        : browser_.folder();
  }

  // Shows a folder in a window of its own, as a tab beside this one.
  void openAside(std::string folder) {
    host.perform([this, folder = std::move(folder)] { return openWith(folder, "Files", true); });
  }

  // Opens each of several entries, asking first where they are many: a folder as openAside does and
  // a file as openFile does, one after another so their windows open in order.
  void openAll(std::vector<ui::files::Item> items) {
    if (items.size() > kMostUnasked && many_.empty()) {
      many_ = std::move(items);
      host.invalidate();
      return;
    }
    host.perform([this, items = std::move(items)] { return openEach(items); });
  }
  base::Async<bool> openEach(std::vector<ui::files::Item> items) {
    for (const auto &item : items) {
      if (!running_) {
        co_return false;
      }
      (void)co_await openWith(item.path, item.folder ? "Files" : "", item.folder);
    }
    co_return true;
  }
  ui::Popup manyQuestion() {
    auto cancel = ui::Action{lifetime_.token(), [this] { many_.clear(); }};
    auto open = ui::Action{
        lifetime_.token(), [this] {
          host.perform([this, items = std::exchange(many_, {})] { return openEach(items); });
        }};
    return ui::question(
        "open-many", "Open",
        {ui::paragraph("question", "Open " + std::to_string(many_.size()) + " items?")},
        {ui::defaultButton("open", "Open", open), ui::button("keep", "Cancel", cancel)}, cancel);
  }

  // Puts the paths of the entries selected on the clipboard as text, a line each, or the path of
  // the folder shown.
  void copyPath() {
    std::string text;
    for (const auto *item : browser_.selectedItems()) {
      text += (text.empty() ? "" : "\n") + item->path;
    }
    if (text.empty()) {
      text = browser_.folder();
    }
    copy(std::move(text), "the path");
  }
  // Puts text on the clipboard, or says that `what` could not be.
  void copy(std::string text, const char *what) {
    host.perform([this, text = std::move(text), what] { return writeText(text, what); });
  }
  base::Async<bool> writeText(std::string text, const char *what) {
    bool written = co_await host.window().writeClipboard(text);
    if (!running_) {
      co_return false;
    }
    if (written) {
      // Files cut before are no longer there to paste.
      organizer_.readClipboard();
    } else {
      browser_.report("Could not copy " + std::string(what) + ".");
    }
    co_return written;
  }

  // Opens a file through the Open service, with the application the person chose for its type or
  // the one the system would choose, or with `application`, as Handler.application names one, in a
  // tab beside this window with `tab`. The application may change the file where this window could.
  // See services/open.md#handlers.
  void openFile(std::string path, std::string application = {}) {
    host.perform([this, path = std::move(path), application = std::move(application)] {
      return openWith(path, application);
    });
  }
  base::Async<bool> openWith(std::string path, std::string application, bool tab = false) {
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
    request.setTab(tab);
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
    auto about = ui::paragraph("about", "Open " + ui::files::leaf(choosing_->path) + " (" +
                                            choosing_->description + ") with:");
    std::vector<ui::Element> rows;
    for (size_t index = 0; index < choosing_->handlers.size(); ++index) {
      const auto &handler = choosing_->handlers[index];
      rows.push_back(ui::radioButton("application-" + std::to_string(index), handler.name,
                                     handler.application, choosing_->application.bind()));
    }
    return ui::question(
        "open-with", "Open With",
        {std::move(about), ui::column("applications", std::move(rows)),
         ui::checkbox("always", "Always use it for this file type", choosing_->always.bind())},
        {ui::defaultButton("open", "Open", {lifetime_.token(), [this] { openChosen(); }}),
         ui::button("keep", "Cancel", cancel)},
        cancel);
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
        browser_.report("Could not save the choice.");
      }
    }
    openFile(choosing->path, application);
  }

  // The views, by the names their commands and the state kept have.
  struct Viewing {
    ui::files::View view;
    std::string_view name;
    const char *title;
  };
  static constexpr Viewing kViews[] = {
      {ui::files::View::Icons, "icons", "View as Icons"},
      {ui::files::View::Details, "details", "View as Details"},
      {ui::files::View::Columns, "columns", "View as Columns"},
  };

  // How the window is laid out is kept between runs in the program's state, for every folder and
  // every window opened after: the view, with how wide its columns and how large its icons are, the
  // widths of the details' columns, what the entries are sorted by, and the sidebar's width.
  static constexpr const char *kViewFile = "View.json";
  static constexpr const char *kWidthsFile = "Columns.json";
  static constexpr const char *kSortFile = "Sort.json";
  static constexpr const char *kSidebarFile = "Sidebar.json";

  // An object kept in one of those files, or an empty one.
  static settings::Value recall(const char *leaf) {
    settings::Value value;
    bool missing = false;
    settings::Diagnostic error;
    if (!settings::state::read(settings::state::file("Files", leaf), value, missing, error)) {
      if (!missing) {
        base::logError("%s was not read: %s", leaf, error.format().c_str());
      }
      return settings::Value(settings::Value::Object{});
    }
    return value.isObject() ? value : settings::Value(settings::Value::Object{});
  }
  static void remember(const char *leaf, settings::Value::Object object) {
    settings::Diagnostic error;
    if (!settings::state::write(settings::state::file("Files", leaf),
                                settings::Value(std::move(object)), error)) {
      base::logError("%s was not saved: %s", leaf, error.format().c_str());
    }
  }
  static std::optional<float> number(const settings::Value &value) {
    return value.isInteger()  ? std::optional(static_cast<float>(value.asInteger()))
           : value.isNumber() ? std::optional(static_cast<float>(value.asNumber()))
                              : std::nullopt;
  }

  void loadLayout() {
    ui::TableWidths widths;
    auto columns = recall(kWidthsFile);
    for (const auto &[key, width] : columns.asObject()) {
      if (auto units = number(width)) {
        widths[key] = *units;
      }
    }
    if (!widths.empty()) {
      browser_.columnWidths(std::move(widths));
    }

    auto sort = recall(kSortFile);
    const auto *column = sort.find("column");
    const auto *descending = sort.find("descending");
    constexpr std::string_view kColumns[] = {ui::files::kName, ui::files::kSize, ui::files::kType,
                                             ui::files::kModified};
    if (column && column->isString() &&
        std::ranges::find(kColumns, std::string_view(column->asString())) != std::end(kColumns)) {
      browser_.sortBy(
          {column->asString(), descending && descending->isBoolean() && descending->asBoolean()});
    }

    auto kept = recall(kViewFile);
    if (const auto *width = kept.find("columnWidth")) {
      if (auto units = number(*width)) {
        browser_.columnWidth(*units);
      }
    }
    if (const auto *size = kept.find("iconSize")) {
      if (auto units = number(*size)) {
        browser_.iconSize(*units);
      }
    }
    if (const auto *name = kept.find("view"); name && name->isString()) {
      if (auto view = std::ranges::find(kViews, std::string_view(name->asString()), &Viewing::name);
          view != std::end(kViews)) {
        browser_.viewAs(view->view);
      }
    }

    auto sidebar = recall(kSidebarFile);
    if (const auto *width = sidebar.find("width")) {
      if (auto units = number(*width)) {
        sidebar_.width(*units);
      }
    }
  }
  void saveWidths() {
    settings::Value::Object object;
    for (const auto &[key, width] : browser_.columnWidths()) {
      object.emplace_back(key, settings::Value(static_cast<int64_t>(std::lround(width))));
    }
    remember(kWidthsFile, std::move(object));
  }
  void saveView() {
    auto view = std::ranges::find(kViews, browser_.viewAs(), &Viewing::view);
    settings::Value::Object object;
    object.emplace_back("view", settings::Value(std::string(view->name)));
    object.emplace_back("columnWidth",
                        settings::Value(static_cast<int64_t>(std::lround(browser_.columnWidth()))));
    object.emplace_back("iconSize",
                        settings::Value(static_cast<int64_t>(std::lround(browser_.iconSize()))));
    remember(kViewFile, std::move(object));
  }
  void saveSort() {
    auto by = browser_.sorting();
    settings::Value::Object object;
    object.emplace_back("column", settings::Value(by.column));
    object.emplace_back("descending", settings::Value(by.descending));
    remember(kSortFile, std::move(object));
  }
  void saveSidebar() {
    settings::Value::Object object;
    object.emplace_back("width",
                        settings::Value(static_cast<int64_t>(std::lround(sidebar_.width()))));
    remember(kSidebarFile, std::move(object));
  }

  // The window is titled with the folder it shows, which is what it comes back to.
  void titled() {
    auto folder = trash_.shown() ? std::string(files::Sidebar::kTrash) : browser_.folder();
    if (folder.empty() || folder == title_) {
      return;
    }
    if (!trash_.shown()) {
      host.setRestore({.files = {{folder}}});
    }
    title_ = folder;
    auto name = trash_.shown()  ? std::string("Trash")
                : folder == "/" ? folder
                                : ui::files::leaf(folder);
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
  // The application's own domain, apps.files, which holds the favorites and its commands' keys.
  std::unique_ptr<settings::Store> own_;
  std::unique_ptr<settings::Watcher> ownWatcher_;
  std::unique_ptr<locale::Follower> region_;
  ui::files::Shortcuts shortcuts_;
  ui::files::FolderWatch folders_{executor_};
  std::unique_ptr<vfs::PathWatch> volumesWatch_;
  // The thumbnails of what the icons view shows, kept in the program's state for every window.
  files::Thumbnails thumbnails_{
      executor_,
      settings::state::file("Files", "Thumbnails"),
      {.changed = [this] { host.invalidate(); }, .idle = [this] { stopIfIdle(); }}};
  // For Control with the wheel: whether it is held, and how far the wheel has turned toward another
  // size, in 120ths of a detent.
  ui::ChordReader chords_;
  int32_t turned_ = 0;
  static constexpr int32_t kDetent = 120;
  // Decodes the pictures the preview window shows, in a helper rather than here.
  ui::files::Previewer previewer_{executor_};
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
  // The entries Enter was pressed on, while it is asked whether to open so many, and how many are
  // opened without asking.
  std::vector<ui::files::Item> many_;
  static constexpr size_t kMostUnasked = 10;
  // The favorites and volumes left of the folder shown.
  files::Sidebar sidebar_{
      {.opened = [this](const std::string &path) { visit(path); },
       .aside = [this](const std::string &folder) { openAside(folder); },
       .trashed =
           [this](std::vector<std::string> paths) {
             organizer_.remove(std::move(paths), false);
             host.invalidate();
           },
       .changed = [this] { saveFavorites(); },
       .filed =
           [this](ui::files::FileList files, std::string folder) {
             organizer_.transfer(std::move(files), std::move(folder));
           },
       .dropped =
           [this](std::vector<std::string> paths, size_t at) {
             host.perform([this, paths = std::move(paths), at] { return addDropped(paths, at); });
           },
       .folder =
           [this](const std::string &path) {
             auto item = std::ranges::find(browser_.shown(), path, &ui::files::Item::path);
             return item != browser_.shown().end() && item->folder;
           },
       .volumeMenu = [this](const files::Sidebar::Volume &volume) { return volumeMenu(volume); },
       .resized = [this] { saveSidebar(); }}};
  ui::files::Browser browser_;
  // What is in the Trash, in place of the folder while it is shown; the thread listing and
  // measuring it; and the folders followed for it.
  files::TrashView trash_{{.putBack =
                               [this](const files::TrashView::Items &items) {
                                 organizer_.putBack(items);
                                 focusEntries();
                               },
                           .erase = [this](const files::TrashView::Items &items) { erase(items); },
                           .back = [this] { leaveTrash(); }}};
  ui::files::Operations trashing_{executor_};
  std::vector<std::string> watched_;
  std::vector<std::unique_ptr<vfs::PathWatch>> trashWatches_;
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
  // The media keys, for a recording or film the preview window plays.
  window::MediaSession media_{executor_, [this](window::MediaKey key) {
                                if (running_ && preview_.pane().press(key)) {
                                  host.invalidate();
                                }
                              }};
  // Cuts, copies, pastes and deletes what the browser shows.
  ui::files::Organizer organizer_{executor_,
                                  host,
                                  browser_,
                                  lifetime_,
                                  [this](window::Status status) { host.setStatus(status); },
                                  [this] { readTrash(); },
                                  [this](const std::string &path) { thumbnails_.forget(path); }};
  // Finds what is sought below the folder shown.
  ui::files::Search search_{executor_, host, browser_};
  // Says what is known of what is selected, which the examiner finds out.
  ui::files::InfoWindow info_{
      {.look = [this](std::vector<std::string> paths,
                      uint64_t request) { examiner_.look(std::move(paths), request); },
       .digest = [this](std::string path,
                        uint64_t request) { examiner_.digest(std::move(path), request); },
       .stop = [this] { examiner_.cancel(); },
       .copy = [this](std::string text) { copy(std::move(text), "the checksum"); },
       .thumbnail = [this](const ui::files::Item &item) { return thumbnails_.of(item); }}};
  ui::files::Examiner examiner_{executor_, host, info_};
  files::Volumes volumes_{executor_,
                          host,
                          lifetime_,
                          {.changed = [this] { placeVolumes(); },
                           .ejected = [this](const std::string &target) { left(target); }}};
  files::Shares shares_{
      executor_,
      host,
      lifetime_,
      volumes_,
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
  return homeFolder();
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
