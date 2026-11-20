#include "playlist.h"
#include <algorithm>
#include <applications/types.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/spawn.h>
#include <base/timer.h>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <keyboard.capnp.h>
#include <locale/locale.h>
#include <memory>
#include <open.rpc.h>
#include <open/intent.h>
#include <optional>
#include <random>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <sys/stat.h>
#include <ui/appearance.h>
#include <ui/files/browser.h>
#include <ui/files/listing.h>
#include <ui/files/preview.h>
#include <ui/host.h>
#include <ui/launcher/menu.h>
#include <ui/settings/window.h>
#include <unistd.h>
#include <vector>
#include <window/window.h>

// The Viewer application: a window showing the files it was opened with, and what can be shown of
// the folders among them, one at a time, through the same pane and helpers as a preview. See
// apps/viewer/README.md.
namespace desktop {
namespace {

// The height of the toolbar along the window's top, which full screen hides.
constexpr float kToolbarHeight = 30;

// The most files the Open service is asked the types of at once.
constexpr size_t kTypeBatch = open::Intent::kMaximumFiles;

// The slide show's interval, in seconds, and the most it may be.
constexpr uint32_t kDefaultInterval = 5;
constexpr uint32_t kLongestInterval = 3600;

// What the application's settings domain says. See apps/viewer/README.md#settings.
struct Preferences {
  uint32_t interval = kDefaultInterval;
  bool shuffle = false;
  bool repeat = false;
};

Preferences preferencesFrom(const settings::Store *store) {
  Preferences preferences;
  if (!store) {
    return preferences;
  }
  if (const auto *value = store->get("interval"); value && value->isInteger()) {
    preferences.interval =
        static_cast<uint32_t>(std::clamp<int64_t>(value->asInteger(), 1, kLongestInterval));
  }
  if (const auto *value = store->get("shuffle"); value && value->isBoolean()) {
    preferences.shuffle = value->asBoolean();
  }
  if (const auto *value = store->get("repeat"); value && value->isBoolean()) {
    preferences.repeat = value->asBoolean();
  }
  return preferences;
}

// Whether two decodes ask for the same pixels, as a file decoded ahead must to be shown.
bool same(const ui::files::Decoding &one, const ui::files::Decoding &other) {
  return one.width == other.width && one.height == other.height && one.fill == other.fill &&
         one.page == other.page;
}

// A film is decoded for the screen, since it is drawn larger or smaller as the window changes
// rather than decoded again, which would start it over.
ui::files::Decoding decodingFor(std::string_view type, ui::files::Decoding decoding) {
  if (type.starts_with("video/")) {
    decoding.width = 0;
    decoding.height = 0;
    decoding.fill = false;
  }
  return decoding;
}

// Room sharing a column's height, to center what is between two of them.
ui::Element filler(std::string key) {
  auto room = ui::column(std::move(key), {});
  room.height = ui::fill();
  return room;
}

class Viewer {
  // Counts a coroutine of this application's, so stopping waits for it.
  struct Work {
    Viewer &owner;
    explicit Work(Viewer &owner) : owner(owner) { ++owner.work_; }
    ~Work() {
      --owner.work_;
      owner.stopIfIdle();
    }
  };

  // The file after the one shown, decoded while that one shows, and the request of the pane's
  // waiting for it, if it was asked for before its answer came.
  struct Ahead {
    std::string path;
    ui::files::Decoding decoding;
    std::optional<ui::files::Preview> preview;
    uint64_t waiting = 0;
  };

public:
  Viewer(base::Executor &executor, std::vector<std::string> given, bool smoke)
      : executor_(executor), given_(std::move(given)), smoke_(smoke),
        playlist_(std::random_device{}()),
        host(
            executor, [this] { return view(); }, fonts_, pictures_, appearance_.current().colors,
            hostOptions()),
        dialog_(executor, host), menu_(executor, host.window(), commands_, appearance_.current(),
                                       {.program = "Viewer", .idle = [this] { stopIfIdle(); }}) {
    commands_.declare([this] { return commands(); });
  }

  int result = 0;

  base::Task start() {
    Work held(*this);
    settings::Diagnostic error;
    settings_ = settings::domain::openApplication(error);
    if (!settings_) {
      base::logWarning("The viewer's settings could not be read: %s.", error.format().c_str());
    }
    preferences_ = preferencesFrom(settings_.get());
    playlist_.shuffle(preferences_.shuffle);
    playlist_.repeat(preferences_.repeat);
    shuffled_.set(preferences_.shuffle);
    repeating_.set(preferences_.repeat);
    ui::rebind(commands_, settings_.get(), "Viewer");
    std::string why;
    typed_ = registry_.read(applications::kTypesPath, why);
    if (!typed_) {
      base::logWarning("The registry of file types could not be read: %s.", why.c_str());
    }
    auto opened = co_await host.window().open("Viewer");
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
    // Sizes and times are written, and a folder's names sorted, as the region settings have it.
    region_ = std::make_unique<locale::Follower>(executor_, [this] {
      if (running_) {
        pane_.conventions(region_->locale());
        host.invalidate();
      }
    });
    pane_.conventions(region_->locale());
    if (settings_) {
      settings_->subscribe(
          "", [this](std::string_view, const settings::Value *, const settings::Value *) {
            if (running_) {
              prefer(preferencesFrom(settings_.get()));
              ui::rebind(commands_, settings_.get(), "Viewer");
            }
          });
      watcher_ = std::make_unique<settings::Watcher>(
          executor_, *settings_, settings::Roots{}, "apps.viewer",
          [](const settings::Diagnostic &failure) {
            base::logWarning("The viewer's settings were not reloaded: %s.",
                             failure.format().c_str());
          });
    }
    if (!host.start()) {
      co_return;
    }
    pace_.set(base::deadlineAfter(std::chrono::hours(24)));
    executor_.spawn(paced());
    executor_.spawn(gather(std::exchange(given_, {})));
  }

  void stop() {
    running_ = false;
    lifetime_.cancel();
    dialog_.cancel();
    menu_.stop();
    ahead_.reset();
    previewer_->stop();
    spare_->stop();
    // Ends the slide show's wait.
    pace_.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
    region_.reset();
    watcher_.reset();
    host.stop();
    stopIfIdle();
  }
  void close() { host.close(); }
  bool drained() const { return work_ == 0 && host.idle() && menu_.idle(); }

private:
  ui::WindowHost::Options hostOptions() {
    ui::WindowHost::Options options;
    options.name = "Viewer";
    options.padding = 0;
    options.tooltips = true;
    options.intercept = [this](const window::Event &event) {
      if (menu_.accept(event)) {
        return true;
      }
      // Escape leaves full screen.
      if (event.kind == window::Input::kKey && event.key == static_cast<uint16_t>(::Key::ESCAPE) &&
          event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE) &&
          host.window().configuration().fullscreen) {
        fullscreen(false);
        return true;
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
    options.presented = [this] {
      if (smoke_) {
        stop();
      }
    };
    return options;
  }

  // ---- What is shown ----

  ui::Element view() {
    const auto &configuration = host.window().configuration();
    auto full = configuration.fullscreen;
    pane_.bare(full);
    if (full != fullscreen_) {
      // Full Screen is checked while it is.
      fullscreen_ = full;
      commands_.refresh();
    }
    // The pane is all of the window but the toolbar, so files are decoded for that.
    auto scale =
        static_cast<float>(configuration.scale ? configuration.scale : window::kUnitScale) /
        static_cast<float>(window::kUnitScale);
    auto width = static_cast<float>(configuration.width);
    auto height = static_cast<float>(configuration.height) - (full ? 0 : kToolbarHeight);
    if (width > 0 && height > 0) {
      pane_.give({width, height}, scale);
    }
    noticeEnd();

    std::vector<ui::Element> parts;
    if (!full) {
      parts.push_back(toolbar());
    }
    ui::Element shown;
    if (pane_.item()) {
      shown = pane_.view(lifetime_);
    } else {
      shown = message();
    }
    shown.height = ui::fill();
    shown.width = ui::fill();
    parts.push_back(std::move(shown));
    auto root = ui::column("window", std::move(parts), {.gap = 0});
    root.width = ui::fill();
    root.height = ui::fill();
    return root;
  }

  // What the window says while it has nothing to show.
  ui::Element message() {
    std::string text = gathering_     ? std::string()
                       : opened_ == 0 ? "Open a picture, a film or a recording to view it."
                                      : "There is nothing here the viewer can show.";
    auto line = ui::label("nothing", text, ui::LabelStyle::Secondary);
    line.width = ui::content();
    auto centered =
        ui::row("nothing-row", {ui::spacer("before"), std::move(line), ui::spacer("after")});
    return ui::column("message", {filler("above"), std::move(centered), filler("below")});
  }

  // Going back and forward, the slide show, shuffling and repeating, where in the playlist the file
  // shown is, and full screen.
  ui::Element toolbar() {
    auto token = lifetime_.token();
    auto previous =
        ui::icon("previous", ui::Icon::Back, "Previous", {token, [this] { step(false); }});
    previous.enabled = playlist_.preceding().has_value();
    previous.tooltip = "Previous";
    auto next = ui::icon("next", ui::Icon::Forward, "Next", {token, [this] { step(true); }});
    next.enabled = playlist_.following().has_value();
    next.tooltip = "Next";
    auto show = ui::button("slideshow", slideshow_ ? "Stop Slide Show" : "Slide Show",
                           {token, [this] { slideshow(!slideshow_); }}, playlist_.size() > 1);
    show.width = 120;
    auto shuffle = ui::checkbox("shuffle", "Shuffle", shuffled_.bind(),
                                {token, [this] { setShuffle(shuffled_.get()); }});
    shuffle.width = ui::content();
    auto repeat = ui::checkbox("repeat", "Repeat", repeating_.bind(),
                               {token, [this] { setRepeat(repeating_.get()); }});
    repeat.width = ui::content();
    std::string where;
    if (!playlist_.empty()) {
      const auto &locale = region_ ? region_->locale() : fallback_;
      where = locale.integer(playlist_.position() + 1) + " of " + locale.integer(playlist_.size());
    }
    auto position = ui::label("position", where);
    auto full = ui::button("fullscreen", "Full Screen", {token, [this] { fullscreen(true); }});
    full.width = 100;
    auto tools = ui::row("tools",
                         {std::move(previous), std::move(next), std::move(show), std::move(shuffle),
                          std::move(repeat), std::move(position), std::move(full)},
                         {.gap = 6});
    // A column, which alone keeps an inset.
    auto bar = ui::column("toolbar", {std::move(tools)}, {.gap = 0, .inset = 3});
    bar.height = kToolbarHeight;
    return bar;
  }

  // Shows the playlist's current file, from the start, and decodes the one after it meanwhile.
  void showCurrent() {
    const auto *entry = playlist_.current();
    if (!entry) {
      return;
    }
    ui::files::Item item;
    item.name = entry->name;
    item.path = entry->path;
    item.size = entry->size;
    item.modified = entry->modified;
    pane_.show(&item);
    ended_ = false;
    ahead();
    pace();
    titled(entry->name);
    commands_.refresh();
    host.invalidate();
  }

  void step(bool forward) {
    if (forward ? playlist_.next() : playlist_.previous()) {
      showCurrent();
    }
  }
  void to(bool first) {
    if (playlist_.empty()) {
      return;
    }
    first ? playlist_.first() : playlist_.last();
    showCurrent();
  }

  // ---- Decoding ----

  std::string typeOf(std::string_view path) const {
    const auto *entry = playlist_.current();
    return entry && entry->path == path ? entry->type : std::string();
  }

  // What the pane asks for: the file decoded ahead, if this is it, or a decode of its own.
  void decode(std::string path, ui::files::Decoding decoding, uint64_t request) {
    decoding = decodingFor(typeOf(path), decoding);
    if (ahead_ && ahead_->path == path && same(ahead_->decoding, decoding) &&
        (!ahead_->preview || ahead_->preview->status != ui::files::Preview::Status::Stopped)) {
      auto ahead = std::exchange(ahead_, nullptr);
      // The helper decoding ahead is the one showing the file now.
      std::swap(previewer_, spare_);
      if (ahead->preview) {
        ui::files::present(*previewer_, host, pane_, lifetime_, request,
                           std::move(*ahead->preview));
      } else {
        ahead->waiting = request;
      }
      return;
    }
    ui::files::decode(*previewer_, host, pane_, lifetime_, std::move(path), decoding, request);
  }

  // Decodes the file after the one shown, unless it is decoding already.
  void ahead() {
    if (!running_) {
      return;
    }
    auto index = playlist_.following();
    const auto *shown = playlist_.current();
    if (!index || !shown || playlist_.entries()[*index].path == shown->path) {
      dropAhead();
      return;
    }
    const auto &entry = playlist_.entries()[*index];
    auto decoding = decodingFor(entry.type, pane_.upcoming());
    if (ahead_ && ahead_->path == entry.path && same(ahead_->decoding, decoding)) {
      return;
    }
    dropAhead();
    auto coming = std::make_shared<Ahead>();
    coming->path = entry.path;
    coming->decoding = decoding;
    ahead_ = coming;
    host.perform([this, coming] { return decodeAhead(coming); });
  }
  void dropAhead() {
    if (ahead_) {
      ahead_.reset();
      spare_->stop();
    }
  }
  base::Async<bool> decodeAhead(std::shared_ptr<Ahead> coming) {
    // The helper this decodes with, which is the one showing the file if it is shown meanwhile.
    auto *previewer = spare_.get();
    auto preview =
        co_await ui::files::decodeAhead(*previewer, host, coming->path, coming->decoding);
    if (!running_) {
      co_return true;
    }
    if (coming->waiting) {
      if (pane_.wants(coming->waiting)) {
        ui::files::present(*previewer, host, pane_, lifetime_, coming->waiting, std::move(preview));
      }
      co_return true;
    }
    if (ahead_ == coming) {
      coming->preview = std::move(preview);
    }
    co_return true;
  }

  // ---- The slide show, and going on at a recording's end ----

  // The slide show moves on from a file that does not play after the interval; a recording or
  // film moves on at its end, whether or not the slide show is on.
  void pace() {
    if (slideshow_) {
      due(base::deadlineAfter(std::chrono::seconds(preferences_.interval)));
    } else {
      due_.reset();
      pace_.set(base::deadlineAfter(std::chrono::hours(24)));
    }
  }
  void due(base::Deadline when) {
    due_ = when;
    pace_.set(when);
  }

  // A recording or film that has reached its end moves on, once.
  void noticeEnd() {
    const auto &playback = pane_.playback();
    if (!playback.ended) {
      ended_ = false;
      return;
    }
    if (!ended_) {
      ended_ = true;
      due(base::deadlineAfter(std::chrono::nanoseconds(0)));
    }
  }

  // Whether what is shown is still playing, or waiting to, so the slide show waits for its end.
  bool playing() const {
    const auto &preview = pane_.preview();
    const auto &playback = pane_.playback();
    return preview.status == ui::files::Preview::Status::Decoded &&
           (preview.kind == ui::files::Preview::Kind::Sound ||
            preview.kind == ui::files::Preview::Kind::Video) &&
           !playback.ended && !playback.unavailable;
  }

  base::Task paced() {
    Work held(*this);
    while (running_) {
      (void)co_await base::Awaitable(executor_, pace_.handle());
      if (!running_) {
        break;
      }
      if (!due_ || base::MonotonicClock::now() < *due_) {
        pace_.set(due_ ? *due_ : base::deadlineAfter(std::chrono::hours(24)));
        continue;
      }
      due_.reset();
      pace_.set(base::deadlineAfter(std::chrono::hours(24)));
      if (playing()) {
        continue;
      }
      if (playlist_.next()) {
        showCurrent();
      } else if (slideshow_) {
        // The end of a playlist that does not repeat ends the slide show.
        slideshow(false);
      }
    }
  }

  void slideshow(bool on) {
    slideshow_ = on && playlist_.size() > 1;
    pace();
    commands_.refresh();
    host.invalidate();
  }

  // ---- Settings ----

  void prefer(Preferences preferences) {
    preferences_ = preferences;
    if (playlist_.shuffled() != preferences.shuffle) {
      playlist_.shuffle(preferences.shuffle);
      ahead();
    }
    if (playlist_.repeating() != preferences.repeat) {
      playlist_.repeat(preferences.repeat);
      ahead();
    }
    shuffled_.set(preferences.shuffle);
    repeating_.set(preferences.repeat);
    commands_.refresh();
    host.invalidate();
  }
  void setShuffle(bool on) {
    auto preferences = preferences_;
    preferences.shuffle = on;
    prefer(preferences);
    save("shuffle", settings::Value(on));
  }
  void setRepeat(bool on) {
    auto preferences = preferences_;
    preferences.repeat = on;
    prefer(preferences);
    save("repeat", settings::Value(on));
  }

  // Keeps a setting for every Viewer window, which the watcher then brings to the others.
  void save(const char *key, settings::Value value) {
    if (!settings_) {
      return;
    }
    settings::Diagnostic error;
    if (!settings_->set(key, std::move(value), error) || !settings_->save(error)) {
      base::logError("The setting %s was not saved: %s", key, error.format().c_str());
    }
  }

  // Viewer --settings, in a process of its own, so it stays open when this window closes.
  void showSettings() {
    const char *self = *base::programPath() ? base::programPath() : "Viewer";
    const char *arguments[] = {"Viewer", "--settings"};
    base::SpawnRequest request;
    request.name = self;
    request.arguments = arguments;
    request.argumentCount = 2;
    uint64_t id = 0;
    if (base::spawn(request, &id) != 0) {
      base::logError("The viewer's settings window could not be opened.");
    }
  }

  // ---- Full screen ----

  void fullscreen(bool on) {
    host.perform([this, on] { return host.window().setFullscreen(on); });
  }

  // ---- Commands ----

  std::vector<ui::Command> commands() {
    auto chord = [](std::string_view text) { return ui::Chord::parse(text).value_or(ui::Chord()); };
    auto full = host.window().configuration().fullscreen;
    std::vector<ui::Command> commands;
    commands.push_back({.id = "previous",
                        .title = "Previous",
                        .keywords = {"back"},
                        .chord = chord("Left"),
                        .enabled = playlist_.preceding().has_value(),
                        .run = [this] { step(false); }});
    commands.push_back({.id = "next",
                        .title = "Next",
                        .keywords = {"forward", "skip"},
                        .chord = chord("Right"),
                        .enabled = playlist_.following().has_value(),
                        .run = [this] { step(true); }});
    commands.push_back({.id = "first",
                        .title = "First",
                        .chord = chord("Home"),
                        .enabled = playlist_.size() > 1,
                        .run = [this] { to(true); }});
    commands.push_back({.id = "last",
                        .title = "Last",
                        .chord = chord("End"),
                        .enabled = playlist_.size() > 1,
                        .run = [this] { to(false); }});
    commands.push_back({.id = "play",
                        .title = "Play or Pause",
                        .keywords = {"pause", "resume", "film", "recording"},
                        .chord = chord("Space"),
                        .run = [this] {
                          pane_.playOrPause();
                          host.invalidate();
                        }});
    commands.push_back(
        {.id = "previous-page", .title = "Previous Page", .chord = chord("PageUp"), .run = [this] {
           pane_.turn(-1);
           host.invalidate();
         }});
    commands.push_back(
        {.id = "next-page", .title = "Next Page", .chord = chord("PageDown"), .run = [this] {
           pane_.turn(1);
           host.invalidate();
         }});
    commands.push_back({.id = "slideshow",
                        .title = "Slide Show",
                        .keywords = {"slideshow", "play all", "presentation"},
                        .chord = chord("F5"),
                        .enabled = playlist_.size() > 1,
                        .checked = slideshow_,
                        .run = [this] { slideshow(!slideshow_); }});
    commands.push_back({.id = "shuffle",
                        .title = "Shuffle",
                        .keywords = {"random"},
                        .chord = chord("Ctrl+H"),
                        .checked = preferences_.shuffle,
                        .run = [this] { setShuffle(!preferences_.shuffle); }});
    commands.push_back({.id = "repeat",
                        .title = "Repeat",
                        .keywords = {"loop"},
                        .chord = chord("Ctrl+T"),
                        .checked = preferences_.repeat,
                        .run = [this] { setRepeat(!preferences_.repeat); }});
    commands.push_back({.id = "fullscreen",
                        .title = "Full Screen",
                        .keywords = {"fullscreen", "maximize"},
                        .chord = chord("F11"),
                        .checked = full,
                        .run = [this] { fullscreen(!host.window().configuration().fullscreen); }});
    commands.push_back(
        {.id = "open", .title = "Open…", .chord = chord("Ctrl+O"), .run = [this] { choose(); }});
    commands.push_back(
        {.id = "close", .title = "Close", .chord = chord("Ctrl+W"), .run = [this] { stop(); }});
    commands.push_back({.id = "settings",
                        .title = "Settings",
                        .keywords = {"preferences", "interval"},
                        .chord = ui::Chord::request(','),
                        .run = [this] { showSettings(); }});
    return commands;
  }

  // ---- Finding what to show ----

  // Shows a file chosen in the system's dialog in place of what was shown.
  void choose() {
    ui::files::SystemFileDialog::Request request;
    request.mode = ui::files::FileDialog::Mode::Open;
    if (const auto *entry = playlist_.current()) {
      request.path = ui::files::parent(entry->path);
    }
    request.chosen = [this](ui::files::SystemFileDialog::Chosen chosen) {
      dropAhead();
      playlist_.clear();
      pane_.show(nullptr);
      executor_.spawn(gather({chosen.path}));
      host.invalidate();
    };
    dialog_.show(std::move(request));
  }

  // The files and folders given, in order: each file as it is, and each folder as what in it can be
  // shown, sorted by name.
  base::Task gather(std::vector<std::string> given) {
    Work held(*this);
    gathering_ = true;
    opened_ += given.size();
    std::vector<std::string> files;
    for (auto &path : given) {
      struct stat status{};
      if (::stat(path.c_str(), &status) == 0 && S_ISDIR(status.st_mode)) {
        co_await add(std::exchange(files, {}), false);
        co_await addFolder(path);
      } else {
        files.push_back(std::move(path));
      }
      if (!running_) {
        co_return;
      }
    }
    co_await add(std::move(files), false);
    gathering_ = false;
    if (running_) {
      commands_.refresh();
      host.invalidate();
    }
  }

  base::Async<bool> addFolder(std::string path) {
    auto listing = co_await ui::files::list(executor_, path);
    if (!running_) {
      co_return false;
    }
    if (listing.status != ui::files::Listing::Status::Listed) {
      base::logWarning("The folder %s could not be listed.", path.c_str());
      co_return false;
    }
    const auto &locale = region_ ? region_->locale() : fallback_;
    ui::files::sort(listing.entries, {std::string(ui::files::kName), false}, locale);
    std::vector<std::string> files;
    for (const auto &entry : listing.entries) {
      if (!entry.folder && !entry.hidden()) {
        files.push_back(ui::files::join(path, entry.name));
      }
    }
    co_return co_await add(std::move(files), true);
  }

  // Adds `paths` to the playlist, a batch at a time as the Open service gives their types, each
  // only if it can be shown where `filtered`.
  base::Async<bool> add(std::vector<std::string> paths, bool filtered) {
    for (size_t at = 0; at < paths.size() && running_; at += kTypeBatch) {
      std::vector<std::string> batch(
          paths.begin() + static_cast<std::ptrdiff_t>(at),
          paths.begin() + static_cast<std::ptrdiff_t>(std::min(paths.size(), at + kTypeBatch)));
      auto types = co_await typesOf(batch);
      if (!running_) {
        co_return false;
      }
      std::vector<viewer::Entry> entries;
      for (size_t index = 0; index < batch.size(); ++index) {
        if (filtered &&
            !viewer::shows(types[index], [this](std::string_view type, std::string_view family) {
              return conforms(type, family);
            })) {
          continue;
        }
        viewer::Entry entry;
        entry.path = batch[index];
        entry.name = ui::files::leaf(entry.path);
        entry.type = types[index];
        struct stat status{};
        if (::stat(entry.path.c_str(), &status) == 0) {
          entry.size = static_cast<uint64_t>(status.st_size);
          entry.modified = static_cast<uint64_t>(status.st_mtime);
        }
        entries.push_back(std::move(entry));
      }
      if (entries.empty()) {
        continue;
      }
      auto first = playlist_.empty();
      playlist_.add(std::move(entries));
      if (first) {
        showCurrent();
      } else {
        ahead();
        commands_.refresh();
        host.invalidate();
      }
    }
    co_return true;
  }

  bool conforms(std::string_view type, std::string_view family) const {
    if (typed_) {
      return registry_.conforms(type, family);
    }
    // Without the registry, a family is everything named under it.
    return family.ends_with("/*") ? type.starts_with(family.substr(0, family.size() - 1))
                                  : type == family;
  }

  // The types of `paths`, as the Open service's sniffer reads them from their contents, or by their
  // names alone where it cannot, as when one is no longer there.
  base::Async<std::vector<std::string>> typesOf(std::vector<std::string> paths) {
    std::vector<std::string> types;
    auto opened = co_await base::openService(executor_, "open");
    if (opened.ok() && running_) {
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Open::kInterfaceId);
      rpc::Open::Client broker(transport);
      transport.start();
      auto request = broker.handlersRequest();
      auto files = request.initFiles(static_cast<unsigned>(paths.size()));
      for (unsigned index = 0; index < files.size(); ++index) {
        files.set(index, paths[index].c_str());
      }
      auto answer = co_await request.send();
      transport.stop();
      if (answer.ok()) {
        auto listed = answer.results().getTypes();
        if (listed.size() == paths.size()) {
          for (auto type : listed) {
            types.emplace_back(type.cStr());
          }
          co_return types;
        }
      }
    }
    for (const auto &path : paths) {
      types.push_back(typed_ ? registry_.byExtension(ui::files::leaf(path)) : std::string());
    }
    co_return types;
  }

  // ---- The window ----

  void titled(std::string title) {
    if (title == title_ || !running_) {
      return;
    }
    title_ = title;
    host.perform([this, title] { return host.window().setTitle(title); });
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
  std::vector<std::string> given_;
  bool smoke_ = false;
  bool running_ = true;
  unsigned work_ = 0;
  ui::Lifetime lifetime_;
  // What the host draws with, declared before it so they outlive it.
  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> watcher_;
  std::unique_ptr<locale::Follower> region_;
  locale::Locale fallback_;
  Preferences preferences_;
  ui::State<bool> shuffled_{false}, repeating_{false};
  applications::Types registry_;
  bool typed_ = false;

  viewer::Playlist playlist_;
  // Whether files given are still being looked at, and how many have been given.
  bool gathering_ = false;
  size_t opened_ = 0;

  // The helper showing the file shown, and the one decoding the file after it.
  std::unique_ptr<ui::files::Previewer> previewer_ =
      std::make_unique<ui::files::Previewer>(executor_);
  std::unique_ptr<ui::files::Previewer> spare_ = std::make_unique<ui::files::Previewer>(executor_);
  std::shared_ptr<Ahead> ahead_;

  // The slide show, when the file shown is due to give way to the next, and the timer waiting for
  // it; and whether the end of the recording shown has been seen.
  bool slideshow_ = false;
  std::optional<base::Deadline> due_;
  base::Timer pace_ = base::Timer::create();
  bool ended_ = false;
  bool fullscreen_ = false;

  std::string title_ = "Viewer";
  ui::Commands commands_;

public:
  ui::WindowHost host;

private:
  ui::files::PreviewPane pane_{
      {.decode = [this](std::string path, ui::files::Decoding decoding,
                        uint64_t request) { decode(std::move(path), decoding, request); },
       .stop = [this] { previewer_->stop(); },
       .ask =
           [this](uint64_t request, ui::files::Asking asking) {
             ui::files::ask(*previewer_, host, pane_, lifetime_, request, asking);
           }}};
  ui::files::SystemFileDialog dialog_;
  ui::launcher::ApplicationMenu menu_;
};

// Viewer --settings [--smoke]: the viewer's settings window, a form over its own domain.
int settingsWindow(bool smoke) {
  settings::Diagnostic error;
  auto store = settings::domain::openApplication(error);
  if (!store) {
    base::logError("The viewer's settings could not be read: %s.", error.format().c_str());
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  settings::Registry registry;
  registry.adopt("apps.viewer", std::move(store));
  settings::FormWindow window(executor, std::move(registry),
                              {.name = "Viewer Settings", .smoke = smoke});
  executor.spawn(window.start());
  executor.run();
  window.stop();
  executor.drain();
  window.close();
  return window.result;
}

// What the window shows: the files it was opened with, or those named on the command line,
// relative to the working directory.
std::vector<std::string> given(const std::vector<const char *> &named) {
  std::vector<std::string> paths;
  if (auto intent = open::takeIntent(); intent && !intent->files.empty()) {
    for (const auto &file : intent->files) {
      paths.push_back(file.path);
    }
    return paths;
  }
  char cwd[1024];
  std::string base = getcwd(cwd, sizeof(cwd)) ? cwd : "/";
  for (const auto *path : named) {
    paths.push_back(ui::files::normalize(path, base));
  }
  return paths;
}
} // namespace

// Viewer [--smoke] [file or folder...] | Viewer --settings [--smoke]
int run(int argc, char **argv) {
  if (argc > 1 && std::strcmp(argv[1], "--settings") == 0) {
    return settingsWindow(argc > 2 && std::strcmp(argv[2], "--smoke") == 0);
  }
  bool smoke = false;
  std::vector<const char *> named;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else if (argv[i][0] != '-') {
      named.push_back(argv[i]);
    } else {
      std::fprintf(stderr,
                   "Usage: Viewer [--smoke] [file or folder...]\n       Viewer --settings\n");
      return 1;
    }
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Viewer application(executor, given(named), smoke);
  executor.spawn(application.start());
  executor.run();
  application.stop();
  executor.drain();
  application.close();
  if (!application.drained()) {
    base::logError("Viewer did not drain pending work.");
    return 1;
  }
  return application.result;
}
} // namespace desktop

int main(int argc, char **argv, char **) { return desktop::run(argc, argv); }
