#include "playlist.h"
#include <algorithm>
#include <applications/types.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/spawn.h>
#include <base/timer.h>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <keyboard.capnp.h>
#include <locale/locale.h>
#include <memory>
#include <open/intent.h>
#include <optional>
#include <random>
#include <set>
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
#include <window/media.h>
#include <window/restore.h>
#include <window/window.h>

// The Viewer application: a window showing the files it was opened with, and what can be shown of
// the folders among them, one at a time, through the same pane and helpers as a preview. See
// apps/viewer/README.md.
namespace desktop {
namespace {

// The HUD over what is shown: its margin within the window, the room inside it and between its
// rows, and how long it stays after the pointer last moved over the window.
constexpr float kHudMargin = 8;
constexpr float kHudInset = 6;
constexpr float kHudGap = 4;
constexpr auto kHudLinger = std::chrono::seconds(3);

// Where the HUD is in the window's tree, to tell whether the pointer is over it.
constexpr std::string_view kHudPath = "window/body/stage/over/hud";

// How wide the playlist beside what is shown is unless the settings say otherwise, the least and
// most it may be, and the least room it leaves what is shown.
constexpr uint32_t kDefaultPlaylistWidth = 240;
constexpr uint32_t kNarrowestPlaylist = 120;
constexpr uint32_t kWidestPlaylist = 2000;
constexpr float kLeastShown = 160;

// How many folders down a folder's playlist looks within the folders in it.
constexpr unsigned kDeepest = 32;

// The slide show's interval, in seconds, and the most it may be; and how far a short and a long
// skip go through a recording or film, in seconds, and the most either may.
constexpr uint32_t kDefaultInterval = 5;
constexpr uint32_t kLongestInterval = 3600;
constexpr uint32_t kDefaultShortSkip = 15;
constexpr uint32_t kDefaultLongSkip = 60;
constexpr uint32_t kLongestSkip = 3600;

// How loud recordings and films play, as a percentage of the way up the volume's decibel scale
// (audio/volume.h): all the way, as recorded, unless the settings say otherwise; and how far
// Volume Up and Volume Down move it.
constexpr uint32_t kLoudest = 100;
constexpr float kVolumeStep = 10;
constexpr auto kSaveAfter = std::chrono::seconds(1);

// What the application's settings domain says. See apps/viewer/README.md#settings.
struct Preferences {
  uint32_t interval = kDefaultInterval;
  bool shuffle = false;
  bool repeat = false;
  bool playlist = false;
  uint32_t shortSkip = kDefaultShortSkip;
  uint32_t longSkip = kDefaultLongSkip;
  uint32_t playlistWidth = kDefaultPlaylistWidth;
  uint32_t volume = kLoudest;
  bool muted = false;
};

// A number of seconds between 1 and `most` from the settings, or nothing.
std::optional<uint32_t> secondsFrom(const settings::Store &store, const char *key, uint32_t most) {
  if (const auto *value = store.get(key); value && value->isInteger()) {
    return static_cast<uint32_t>(std::clamp<int64_t>(value->asInteger(), 1, most));
  }
  return std::nullopt;
}

Preferences preferencesFrom(const settings::Store *store) {
  Preferences preferences;
  if (!store) {
    return preferences;
  }
  preferences.interval =
      secondsFrom(*store, "interval", kLongestInterval).value_or(kDefaultInterval);
  preferences.shortSkip =
      secondsFrom(*store, "shortSkip", kLongestSkip).value_or(kDefaultShortSkip);
  preferences.longSkip = secondsFrom(*store, "longSkip", kLongestSkip).value_or(kDefaultLongSkip);
  if (const auto *value = store->get("playlistWidth"); value && value->isInteger()) {
    preferences.playlistWidth = static_cast<uint32_t>(
        std::clamp<int64_t>(value->asInteger(), kNarrowestPlaylist, kWidestPlaylist));
  }
  auto flag = [&](const char *key, bool &into) {
    if (const auto *value = store->get(key); value && value->isBoolean()) {
      into = value->asBoolean();
    }
  };
  flag("shuffle", preferences.shuffle);
  flag("repeat", preferences.repeat);
  flag("playlist", preferences.playlist);
  flag("muted", preferences.muted);
  if (const auto *value = store->get("volume"); value && value->isInteger()) {
    preferences.volume =
        static_cast<uint32_t>(std::clamp<int64_t>(value->asInteger(), 0, kLoudest));
  }
  return preferences;
}

// A skip's length as a command's title says it: "15 Seconds", "1 Minute".
std::string spanOf(uint32_t seconds) {
  if (seconds % 60 == 0) {
    auto minutes = seconds / 60;
    return std::to_string(minutes) + (minutes == 1 ? " Minute" : " Minutes");
  }
  return std::to_string(seconds) + (seconds == 1 ? " Second" : " Seconds");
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
  // What the window starts with: files and folders, the one of the files in them shown first, or
  // empty for the first, and for a document, its page, counted from one.
  struct Start {
    std::vector<std::string> given;
    std::string at;
    uint32_t page = 0;
  };

  Viewer(base::Executor &executor, Start start, bool smoke)
      : executor_(executor), given_(std::move(start.given)), at_(std::move(start.at)),
        page_(start.page), smoke_(smoke), playlist_(std::random_device{}()),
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
    listWidth_.set(static_cast<float>(preferences_.playlistWidth));
    pane_.level(static_cast<float>(preferences_.volume), preferences_.muted);
    playlist_.shuffle(preferences_.shuffle);
    playlist_.repeat(preferences_.repeat);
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
    stir();
    executor_.spawn(rests());
    executor_.spawn(gather(given_, generation_));
  }

  void stop() {
    running_ = false;
    lifetime_.cancel();
    dialog_.cancel();
    menu_.stop();
    media_.stop();
    ahead_.reset();
    previewer_->stop();
    spare_->stop();
    // Ends the slide show's wait, and the HUD's.
    pace_.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
    restTimer_.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
    // Writes a volume changed a moment ago now.
    saveTimer_.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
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

  // What the window comes back to: what it was given, showing what it shows now.
  void remember() {
    window::Restore restore;
    for (size_t index = 0; index < std::min(given_.size(), window::kMaximumRestoreFiles); ++index) {
      restore.files.push_back({given_[index]});
    }
    if (const auto *entry = playlist_.current(); entry && !restore.files.empty()) {
      if (auto page = pane_.page()) {
        restore.files.front().line = *page + 1;
      }
      if (given_.size() > 1 || entry->path != given_.front()) {
        restore.arguments = {"--at", entry->path};
      }
    }
    host.setRestore(std::move(restore));
  }

  ui::Element view() {
    if (!gathering_) {
      remember();
    }
    const auto &configuration = host.window().configuration();
    auto full = configuration.fullscreen;
    pane_.bare(full);
    if (full != fullscreen_) {
      // Full Screen is checked while it is.
      fullscreen_ = full;
      commands_.refresh();
    }
    // The pane is all of the window, so files are decoded for that.
    auto scale =
        static_cast<float>(configuration.scale ? configuration.scale : window::kUnitScale) /
        static_cast<float>(window::kUnitScale);
    // Less the playlist and the splitter beside it, while that shows.
    auto listed = preferences_.playlist && !playlist_.empty();
    auto width =
        static_cast<float>(configuration.width) - (listed ? listWidth() + ui::kSplitterWidth : 0);
    auto height = static_cast<float>(configuration.height);
    if (width > 0 && height > 0) {
      pane_.give({width, height}, scale, fonts_.growth());
    }
    noticeEnd();
    reportPlayback();

    ui::Element shown;
    if (pane_.item()) {
      // The HUD over what is shown, which hides with the cursor while the pointer is still.
      auto idle = resting();
      std::vector<ui::Element> layered{pane_.view(lifetime_)};
      if (!idle) {
        layered.push_back(overlay());
      }
      shown = ui::layers("stage", std::move(layered),
                         {.moved = {lifetime_.token(), [this] { stir(); }}, .idle = idle});
    } else {
      shown = message();
    }
    shown.height = ui::fill();
    shown.width = ui::fill();
    std::vector<ui::Element> across;
    if (listed) {
      across.push_back(list());
      across.push_back(splitter());
    }
    across.push_back(std::move(shown));
    auto body = ui::row("body", std::move(across), {.gap = 0});
    body.width = ui::fill();
    body.height = ui::fill();
    auto root = ui::column("window", {std::move(body)}, {.gap = 0});
    root.width = ui::fill();
    root.height = ui::fill();
    return root;
  }

  // What the window says while it has nothing to show, with buttons opening something while
  // nothing has been opened.
  ui::Element message() {
    auto unopened = !gathering_ && opened_ == 0;
    std::string text = gathering_ ? std::string()
                       : unopened ? "Open a picture, video, sound or folder."
                                  : "Nothing here can be shown.";
    auto line = ui::label("nothing", text, ui::LabelStyle::Secondary);
    line.width = ui::content();
    std::vector<ui::Element> parts{
        ui::row("nothing-row", {ui::spacer("before"), std::move(line), ui::spacer("after")})};
    if (unopened) {
      auto token = lifetime_.token();
      auto open = ui::button("open", "Open…",
                             {token, [this] { choose(ui::files::FileDialog::Mode::Open); }});
      auto folder = ui::button("open-folder", "Open Folder…",
                               {token, [this] { choose(ui::files::FileDialog::Mode::Folder); }});
      open.width = ui::content();
      folder.width = ui::content();
      parts.push_back(
          ui::row("buttons",
                  {ui::spacer("before"), std::move(open), std::move(folder), ui::spacer("after")},
                  {.gap = 8}));
    }
    auto middle = ui::column("middle", std::move(parts), {.gap = 12});
    return ui::column("message", {filler("above"), std::move(middle), filler("below")});
  }

  // ---- The playlist ----

  // Every file on the playlist, in the order they were given and found, beside what is shown,
  // with the one shown selected; selecting another shows it.
  ui::Element list() {
    selected_.set(playlist_.index());
    ui::Table table;
    table.columns = {{"name", {}, ui::fill()}};
    table.count = playlist_.size();
    table.row = [this](size_t index) {
      const auto &entries = playlist_.entries();
      if (index >= entries.size()) {
        return ui::TableRow{};
      }
      return ui::TableRow{.cells = {entries[index].name}, .identity = entries[index].path};
    };
    table.selected = selected_.bind();
    table.header = false;
    table.keepSelection = true;
    table.selectionChanged = {lifetime_.token(), [this] {
                                auto chosen = selected_.get();
                                if (chosen && chosen != playlist_.index() &&
                                    *chosen < playlist_.size()) {
                                  playlist_.select(*chosen);
                                  showCurrent();
                                }
                              }};
    auto made = ui::table("playlist", std::move(table));
    made.width = listWidth();
    made.height = ui::fill();
    return made;
  }

  // How wide the playlist is: as a person dragged it, or the settings say, leaving what is shown
  // room.
  float listWidth() {
    auto room =
        static_cast<float>(host.window().configuration().width) - ui::kSplitterWidth - kLeastShown;
    return std::max(static_cast<float>(kNarrowestPlaylist),
                    std::min(listWidth_.get(), std::floor(room)));
  }

  // The bar between the playlist and what is shown, which a person drags to share the window's
  // width differently, and the width they leave it at lasts.
  ui::Element splitter() {
    auto room =
        static_cast<float>(host.window().configuration().width) - ui::kSplitterWidth - kLeastShown;
    ui::Split split{.least = static_cast<float>(kNarrowestPlaylist),
                    .most = std::clamp(std::floor(room), static_cast<float>(kNarrowestPlaylist),
                                       static_cast<float>(kWidestPlaylist))};
    return ui::splitter("split", "Playlist width", listWidth_.bind(), split,
                        {lifetime_.token(), [this] {
                           auto width = static_cast<uint32_t>(listWidth_.get());
                           preferences_.playlistWidth = width;
                           save("playlistWidth", settings::Value(static_cast<int64_t>(width)));
                         }});
  }

  // ---- The HUD ----

  // A panel along the foot of what is shown, above its status line: the file's name and where it
  // is in the playlist, over its controls.
  ui::Element overlay() {
    auto panel = ui::hud("hud", {heading(), controls()}, {.gap = kHudGap, .inset = kHudInset});
    auto foot = ui::column("foot", {});
    foot.height = pane_.foot();
    return ui::column("over", {filler("above"), std::move(panel), std::move(foot)},
                      {.gap = 0, .inset = kHudMargin});
  }

  // The name of the file shown, and where it is in the playlist (3 of 12) when there is more than
  // one.
  ui::Element heading() {
    const auto *entry = playlist_.current();
    auto name = ui::label("title", entry ? entry->name : std::string(), ui::LabelStyle::Heading);
    std::vector<ui::Element> parts{std::move(name)};
    if (playlist_.size() > 1) {
      const auto &locale = region_ ? region_->locale() : fallback_;
      auto where = ui::label("position", locale.integer(playlist_.position() + 1) + " of " +
                                             locale.integer(playlist_.size()));
      where.width = ui::content();
      parts.push_back(std::move(where));
    }
    return ui::row("heading", std::move(parts), {.gap = 8});
  }

  // Previous and Next while there is more than one file, a recording's or film's controls between
  // them, and the playlist, the slide show, Shuffle and Repeat, and Full Screen at the end; each a
  // symbol.
  ui::Element controls() {
    auto token = lifetime_.token();
    auto many = playlist_.size() > 1;
    auto symbol = [&](std::string key, ui::Icon glyph, std::string name, bool enabled,
                      std::function<void()> run) {
      auto made = ui::icon(std::move(key), glyph, name, {token, std::move(run)});
      made.enabled = enabled;
      made.tooltip = std::move(name);
      return made;
    };
    auto latched = [&](std::string key, ui::Icon glyph, std::string name, bool on,
                       std::function<void()> run) {
      auto made = ui::latch(std::move(key), glyph, name, on, {token, std::move(run)});
      made.tooltip = std::move(name);
      return made;
    };
    std::vector<ui::Element> parts;
    if (many) {
      parts.push_back(symbol("previous", ui::Icon::SkipBack, "Previous",
                             playlist_.preceding().has_value(), [this] { step(false); }));
    }
    std::vector<ui::Element> playing;
    if (pane_.plays()) {
      playing = pane_.controls(lifetime_);
    }
    // The play button between Previous and Next, and the slider and time after them.
    if (!playing.empty()) {
      parts.push_back(std::move(playing.front()));
    }
    if (many) {
      parts.push_back(symbol("next", ui::Icon::SkipForward, "Next",
                             playlist_.following().has_value(), [this] { step(true); }));
    }
    if (playing.size() > 1) {
      for (auto part = playing.begin() + 1; part != playing.end(); ++part) {
        parts.push_back(std::move(*part));
      }
    } else if (pane_.preview().kind == ui::files::Preview::Kind::Video &&
               pane_.playback().unavailable) {
      parts.push_back(ui::label("why", "The video could not be shown.", ui::LabelStyle::Secondary));
    } else {
      parts.push_back(ui::spacer("between"));
    }
    parts.push_back(latched("playlist", ui::Icon::Playlist, "Playlist", preferences_.playlist,
                            [this] { setPlaylist(!preferences_.playlist); }));
    if (many) {
      parts.push_back(latched("slideshow", ui::Icon::SlideShow,
                              slideshow_ ? "Stop Slide Show" : "Slide Show", slideshow_,
                              [this] { slideshow(!slideshow_); }));
      parts.push_back(latched("shuffle", ui::Icon::Shuffle, "Shuffle", preferences_.shuffle,
                              [this] { setShuffle(!preferences_.shuffle); }));
      parts.push_back(latched("repeat", ui::Icon::Repeat, "Repeat", preferences_.repeat,
                              [this] { setRepeat(!preferences_.repeat); }));
    }
    auto full = host.window().configuration().fullscreen;
    parts.push_back(symbol("fullscreen", full ? ui::Icon::LeaveFullScreen : ui::Icon::FullScreen,
                           full ? "Leave Full Screen" : "Full Screen", true,
                           [this, full] { fullscreen(!full); }));
    return ui::row("controls", std::move(parts));
  }

  // The pointer moved over the window: the HUD shows, and hides kHudLinger after it last moved.
  void stir() {
    rest_ = base::deadlineAfter(kHudLinger);
    if (!armed_) {
      armed_ = true;
      restTimer_.set(rest_);
    }
  }

  // Whether the HUD is hidden: the pointer has been still for kHudLinger and is not over it. It
  // stays over a recording, whose card it does not hide, and over a recording or film that is not
  // playing.
  bool resting() const {
    if (base::MonotonicClock::now() < rest_) {
      return false;
    }
    const auto &preview = pane_.preview();
    if (preview.status == ui::files::Preview::Status::Decoded &&
        preview.kind == ui::files::Preview::Kind::Sound) {
      return false;
    }
    if (pane_.plays() && (!pane_.playback().playing || pane_.playback().ended)) {
      return false;
    }
    const auto &tree = host.tree();
    if (const auto *over = tree.find(kHudPath)) {
      const auto &bounds = over->bounds;
      auto x = tree.pointerX(), y = tree.pointerY();
      if (x >= bounds.x && x < bounds.x + bounds.width && y >= bounds.y &&
          y < bounds.y + bounds.height) {
        return false;
      }
    }
    return true;
  }

  // Draws the window again once the pointer has rested, to hide the HUD.
  base::Task rests() {
    Work held(*this);
    while (running_) {
      (void)co_await base::Awaitable(executor_, restTimer_.handle());
      if (!running_) {
        break;
      }
      if (base::MonotonicClock::now() < rest_) {
        restTimer_.set(rest_);
        continue;
      }
      armed_ = false;
      restTimer_.set(base::deadlineAfter(std::chrono::hours(24)));
      host.invalidate();
    }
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
    auto page = std::exchange(page_, 0);
    pane_.show(&item, page ? page - 1 : 0);
    ended_ = false;
    ahead();
    pace();
    // The HUD shows a while, saying what is shown now.
    stir();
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
    if (preferences.playlistWidth != preferences_.playlistWidth) {
      listWidth_.set(static_cast<float>(preferences.playlistWidth));
    }
    // Another window's volume, or the settings window's, plays here too.
    if (preferences.volume != preferences_.volume || preferences.muted != preferences_.muted) {
      pane_.level(static_cast<float>(preferences.volume), preferences.muted);
    }
    preferences_ = preferences;
    if (playlist_.shuffled() != preferences.shuffle) {
      playlist_.shuffle(preferences.shuffle);
      ahead();
    }
    if (playlist_.repeating() != preferences.repeat) {
      playlist_.repeat(preferences.repeat);
      ahead();
    }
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
  void setPlaylist(bool on) {
    auto preferences = preferences_;
    preferences.playlist = on;
    prefer(preferences);
    save("playlist", settings::Value(on));
  }

  // ---- How loud ----

  // A person changed how loud recordings and films play, which every Viewer window plays at from
  // now on. A drag of the volume slider changes it many times, so the settings are written once it
  // has been still for kSaveAfter.
  void keepVolume() {
    auto volume = static_cast<uint32_t>(std::lround(pane_.volume()));
    auto muted = pane_.muted();
    auto changed = false;
    if (volume != preferences_.volume) {
      preferences_.volume = volume;
      changed = stage("volume", settings::Value(static_cast<int64_t>(volume))) || changed;
    }
    if (muted != preferences_.muted) {
      preferences_.muted = muted;
      changed = stage("muted", settings::Value(muted)) || changed;
    }
    if (!changed) {
      return;
    }
    unsaved_ = base::deadlineAfter(kSaveAfter);
    if (!saving_) {
      saving_ = true;
      saveTimer_.set(unsaved_);
      executor_.spawn(saveLater());
    }
  }
  base::Task saveLater() {
    Work held(*this);
    while (running_ && base::MonotonicClock::now() < unsaved_) {
      saveTimer_.set(unsaved_);
      (void)co_await base::Awaitable(executor_, saveTimer_.handle());
    }
    saving_ = false;
    settings::Diagnostic error;
    if (settings_ && !settings_->save(error)) {
      base::logError("The volume was not saved: %s", error.format().c_str());
    }
  }

  // Volume Up and Down move a step, and Mute mutes or unmutes, showing the HUD a while, its
  // controls saying where it went.
  void louder(float by) {
    pane_.setVolume(std::clamp(pane_.volume() + by, 0.0f, static_cast<float>(kLoudest)));
    stir();
    host.invalidate();
  }
  void mute() {
    pane_.mute(!pane_.muted());
    stir();
    host.invalidate();
  }

  // ---- Skipping through a recording or film ----

  void skip(bool forward, uint32_t seconds) {
    auto milliseconds = static_cast<int64_t>(seconds) * 1000;
    // The HUD shows a while, its slider saying where it went.
    pane_.skip(forward ? milliseconds : -milliseconds);
    stir();
    host.invalidate();
  }

  // Sets a setting without writing it yet; false where it could not be.
  bool stage(const char *key, settings::Value value) {
    settings::Diagnostic error;
    if (settings_ && !settings_->set(key, std::move(value), error)) {
      base::logError("The setting %s was not set: %s", key, error.format().c_str());
      return false;
    }
    return bool(settings_);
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

  // ---- The media keys ----

  // Says whether what is shown plays. A recording or film at its end that gives way to the next
  // says nothing: what plays goes on.
  void reportPlayback() {
    if (pane_.playback().ended && playlist_.following()) {
      return;
    }
    if (auto playback = pane_.media()) {
      media_.report(*playback);
    }
  }

  void pressed(window::MediaKey key) {
    if (!running_) {
      return;
    }
    if ((key == window::MediaKey::kNext) || (key == window::MediaKey::kPrevious)) {
      step(key == window::MediaKey::kNext);
      return;
    }
    // The HUD shows a while, saying what the key did.
    if (pane_.press(key)) {
      stir();
      host.invalidate();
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
    commands.push_back({.id = "open", .title = "Open…", .chord = chord("Super+O"), .run = [this] {
                          choose(ui::files::FileDialog::Mode::Open);
                        }});
    commands.push_back({.id = "open-folder",
                        .title = "Open Folder…",
                        .keywords = {"directory", "album"},
                        .chord = chord("Super+Shift+O"),
                        .run = [this] { choose(ui::files::FileDialog::Mode::Folder); }});
    commands.push_back({.id = "previous",
                        .title = "Previous",
                        .menu = "Go",
                        .separated = true,
                        .keywords = {"back"},
                        .chord = chord("Left"),
                        .enabled = playlist_.preceding().has_value(),
                        .run = [this] { step(false); }});
    commands.push_back({.id = "next",
                        .title = "Next",
                        .menu = "Go",
                        .keywords = {"forward", "skip"},
                        .chord = chord("Right"),
                        .enabled = playlist_.following().has_value(),
                        .run = [this] { step(true); }});
    commands.push_back({.id = "first",
                        .title = "First",
                        .menu = "Go",
                        .chord = chord("Home"),
                        .enabled = playlist_.size() > 1,
                        .run = [this] { to(true); }});
    commands.push_back({.id = "last",
                        .title = "Last",
                        .menu = "Go",
                        .chord = chord("End"),
                        .enabled = playlist_.size() > 1,
                        .run = [this] { to(false); }});
    commands.push_back({.id = "previous-page",
                        .title = "Previous Page",
                        .menu = "Go",
                        .separated = true,
                        .chord = chord("PageUp"),
                        .run = [this] {
                          pane_.turn(-1);
                          host.invalidate();
                        }});
    commands.push_back({.id = "next-page",
                        .title = "Next Page",
                        .menu = "Go",
                        .chord = chord("PageDown"),
                        .run = [this] {
                          pane_.turn(1);
                          host.invalidate();
                        }});
    commands.push_back({.id = "play",
                        .title = "Play or Pause",
                        .menu = "Playback",
                        .keywords = {"pause", "resume", "film", "recording"},
                        .chord = chord("Space"),
                        .run = [this] {
                          // The HUD shows a while, saying which it did.
                          if (pane_.playOrPause()) {
                            stir();
                          }
                          host.invalidate();
                        }});
    auto plays = pane_.plays();
    auto skipping = [&](std::string id, bool forward, uint32_t seconds, std::string_view keys,
                        bool separated = false) {
      commands.push_back({.id = std::move(id),
                          .title = (forward ? "Forward " : "Back ") + spanOf(seconds),
                          .menu = "Playback",
                          .separated = separated,
                          .keywords = {"skip", forward ? "fast forward" : "rewind", "seek"},
                          .chord = chord(keys),
                          .enabled = plays,
                          .repeats = true,
                          .run = [this, forward, seconds] { skip(forward, seconds); }});
    };
    skipping("skip-back", false, preferences_.shortSkip, ",", true);
    skipping("skip-forward", true, preferences_.shortSkip, ".");
    skipping("long-skip-back", false, preferences_.longSkip, ";");
    skipping("long-skip-forward", true, preferences_.longSkip, "'");
    commands.push_back({.id = "shuffle",
                        .title = "Shuffle",
                        .menu = "Playback",
                        .separated = true,
                        .keywords = {"random"},
                        .chord = chord("Ctrl+H"),
                        .checked = preferences_.shuffle,
                        .run = [this] { setShuffle(!preferences_.shuffle); }});
    commands.push_back({.id = "repeat",
                        .title = "Repeat",
                        .menu = "Playback",
                        .keywords = {"loop"},
                        .chord = chord("Ctrl+T"),
                        .checked = preferences_.repeat,
                        .run = [this] { setRepeat(!preferences_.repeat); }});
    commands.push_back({.id = "volume-up",
                        .title = "Volume Up",
                        .menu = "Volume",
                        .keywords = {"louder", "sound"},
                        .chord = chord("Up"),
                        .enabled = pane_.volume() < kLoudest || pane_.muted(),
                        .repeats = true,
                        .run = [this] { louder(kVolumeStep); }});
    commands.push_back({.id = "volume-down",
                        .title = "Volume Down",
                        .menu = "Volume",
                        .keywords = {"quieter", "softer", "sound"},
                        .chord = chord("Down"),
                        .enabled = pane_.volume() > 0,
                        .repeats = true,
                        .run = [this] { louder(-kVolumeStep); }});
    commands.push_back({.id = "mute",
                        .title = "Mute",
                        .menu = "Volume",
                        .separated = true,
                        .keywords = {"silence", "sound", "unmute"},
                        .chord = chord("M"),
                        .checked = pane_.muted(),
                        .run = [this] { mute(); }});
    commands.push_back({.id = "playlist",
                        .title = "Playlist",
                        .separated = true,
                        .keywords = {"list", "files", "sidebar"},
                        .chord = chord("Ctrl+L"),
                        .checked = preferences_.playlist,
                        .run = [this] { setPlaylist(!preferences_.playlist); }});
    commands.push_back({.id = "slideshow",
                        .title = "Slide Show",
                        .keywords = {"slideshow", "play all", "presentation"},
                        .chord = chord("F5"),
                        .enabled = playlist_.size() > 1,
                        .checked = slideshow_,
                        .run = [this] { slideshow(!slideshow_); }});
    commands.push_back({.id = "fullscreen",
                        .title = "Full Screen",
                        .keywords = {"fullscreen", "maximize"},
                        .chord = chord("F11"),
                        .checked = full,
                        .run = [this] { fullscreen(!host.window().configuration().fullscreen); }});
    commands.push_back({.id = "settings",
                        .title = "Settings",
                        .separated = true,
                        .keywords = {"preferences", "interval"},
                        .chord = ui::Chord::request(','),
                        .run = [this] { showSettings(); }});
    commands.push_back(
        {.id = "close", .title = "Close", .chord = chord("Super+W"), .run = [this] { stop(); }});
    return commands;
  }

  // ---- Finding what to show ----

  // Shows a file, or a folder, chosen in the system's dialog in place of what was shown.
  void choose(ui::files::FileDialog::Mode mode) {
    ui::files::SystemFileDialog::Request request;
    request.mode = mode;
    if (const auto *entry = playlist_.current()) {
      request.path = ui::files::parent(entry->path);
    }
    request.chosen = [this](ui::files::SystemFileDialog::Chosen chosen) {
      // Ends gathering what was shown before.
      ++generation_;
      dropAhead();
      playlist_.clear();
      pane_.show(nullptr);
      slideshow(false);
      opened_ = 0;
      given_ = {chosen.path};
      at_.clear();
      executor_.spawn(gather(given_, generation_));
    };
    dialog_.show(std::move(request));
  }

  // Whether what `generation` gathers is still wanted: nothing has been chosen in its place.
  bool wanted(uint64_t generation) const { return running_ && generation == generation_; }

  // The files and folders given, in order: each file as it is, and each folder as what in it and
  // in the folders within it can be shown. Nothing given is read until it is shown, so a file is
  // known by its name alone.
  base::Task gather(std::vector<std::string> given, uint64_t generation) {
    Work held(*this);
    gathering_ = true;
    opened_ += given.size();
    std::vector<viewer::Entry> files;
    for (auto &path : given) {
      struct stat status{};
      auto found = ::stat(path.c_str(), &status) == 0;
      if (found && S_ISDIR(status.st_mode)) {
        add(std::exchange(files, {}));
        co_await addFolder(path, generation);
      } else {
        auto entry = entryFor(std::move(path));
        if (found) {
          entry.size = static_cast<uint64_t>(status.st_size);
          entry.modified = static_cast<uint64_t>(status.st_mtime);
        }
        files.push_back(std::move(entry));
      }
      if (!wanted(generation)) {
        co_return;
      }
    }
    add(std::move(files));
    gathering_ = false;
    // The file to show first is no longer among them.
    if (!std::exchange(at_, {}).empty() && !playlist_.empty()) {
      showCurrent();
    }
    commands_.refresh();
    host.invalidate();
  }

  // Adds what can be shown in the folder `root` and the folders within it, depth first: each
  // folder's files sorted by name as Files sorts them, then each folder within it in the same
  // order, leaving out hidden files and folders. Each folder's files are added as it is listed, so
  // the first shows while the rest are still being looked through. A folder reached again through
  // a link is not looked through twice.
  base::Async<bool> addFolder(std::string root, uint64_t generation) {
    struct Waiting {
      std::string path;
      unsigned depth = 0;
    };
    std::vector<Waiting> waiting{{std::move(root), 0}};
    std::set<std::pair<uint64_t, uint64_t>> seen;
    while (!waiting.empty()) {
      auto folder = std::move(waiting.back());
      waiting.pop_back();
      struct stat status{};
      if (::stat(folder.path.c_str(), &status) == 0 && status.st_ino != 0 &&
          !seen.insert({static_cast<uint64_t>(status.st_dev), static_cast<uint64_t>(status.st_ino)})
               .second) {
        continue;
      }
      auto listing = co_await ui::files::list(executor_, folder.path);
      if (!wanted(generation)) {
        co_return false;
      }
      if (listing.status != ui::files::Listing::Status::Listed) {
        base::logWarning("The folder %s could not be listed.", folder.path.c_str());
        continue;
      }
      const auto &locale = region_ ? region_->locale() : fallback_;
      ui::files::sort(listing.entries, {std::string(ui::files::kName), false}, locale);
      std::vector<viewer::Entry> files;
      std::vector<std::string> within;
      for (auto &listed : listing.entries) {
        if (listed.hidden()) {
          continue;
        }
        auto path = ui::files::join(folder.path, listed.name);
        if (listed.folder) {
          if (folder.depth < kDeepest) {
            within.push_back(std::move(path));
          }
          continue;
        }
        auto entry = entryFor(std::move(path));
        if (!showable(entry.type)) {
          continue;
        }
        entry.size = listed.size;
        entry.modified = listed.modified;
        files.push_back(std::move(entry));
      }
      add(std::move(files));
      // The first folder within it is looked through next.
      for (auto next = within.rbegin(); next != within.rend(); ++next) {
        waiting.push_back({std::move(*next), folder.depth + 1});
      }
    }
    co_return true;
  }

  // A file to show, its type known by its name.
  viewer::Entry entryFor(std::string path) const {
    viewer::Entry entry;
    entry.name = ui::files::leaf(path);
    entry.type = typed_ ? registry_.byExtension(entry.name) : std::string();
    entry.path = std::move(path);
    return entry;
  }

  // Whether a file in a folder of `type`, by its name, goes on the playlist: one of a type the
  // viewer shows, or any file when the registry of types could not be read.
  bool showable(std::string_view type) const {
    if (!typed_) {
      return true;
    }
    return viewer::shows(type, [this](std::string_view type, std::string_view family) {
      return registry_.conforms(type, family);
    });
  }

  // Adds `entries` to the playlist, showing the first if nothing was shown, or while there is a
  // file to show first, that one once it is added.
  void add(std::vector<viewer::Entry> entries) {
    if (entries.empty()) {
      return;
    }
    auto first = playlist_.empty();
    playlist_.add(std::move(entries));
    if (!at_.empty()) {
      const auto &all = playlist_.entries();
      auto found = std::ranges::find(all, at_, &viewer::Entry::path);
      if (found == all.end()) {
        return;
      }
      playlist_.select(static_cast<size_t>(found - all.begin()));
      at_.clear();
      first = true;
    }
    if (first) {
      showCurrent();
    } else {
      ahead();
      commands_.refresh();
      host.invalidate();
    }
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
  // The files and folders shown, the file in them to show first until it is, and for a document,
  // the page it starts at, counted from one.
  std::vector<std::string> given_;
  std::string at_;
  uint32_t page_ = 0;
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
  applications::Types registry_;
  bool typed_ = false;

  viewer::Playlist playlist_;
  // The entry the playlist beside what is shown has selected, and how wide the playlist is.
  ui::State<std::optional<size_t>> selected_{std::nullopt};
  ui::State<float> listWidth_{static_cast<float>(kDefaultPlaylistWidth)};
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

  // When the volume a person changed is written to the settings, unless they change it again
  // first, the timer waiting for that, and whether it is waiting.
  base::Deadline unsaved_{};
  base::Timer saveTimer_ = base::Timer::create();
  bool saving_ = false;

  // When the HUD hides unless the pointer moves first, the timer waiting for it, and whether it is
  // set to.
  base::Deadline rest_{};
  base::Timer restTimer_ = base::Timer::create();
  bool armed_ = false;

  // Counts what has been chosen to show, so gathering what was shown before stops.
  uint64_t generation_ = 0;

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
           },
       .controls = false,
       .leveled =
           [this] {
             keepVolume();
             commands_.refresh();
           }}};
  ui::files::SystemFileDialog dialog_;
  ui::launcher::ApplicationMenu menu_;
  window::MediaSession media_{executor_, [this](window::MediaKey key) { pressed(key); }};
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
// relative to the working directory, starting at the one `at` names, if any. The line an opening
// names is the page of a document.
Viewer::Start starting(const std::vector<const char *> &named, const char *at) {
  Viewer::Start start;
  char cwd[1024];
  std::string base = getcwd(cwd, sizeof(cwd)) ? cwd : "/";
  if (at) {
    start.at = ui::files::normalize(at, base);
  }
  if (auto intent = open::takeIntent(); intent && !intent->files.empty()) {
    for (const auto &file : intent->files) {
      start.given.push_back(file.path);
    }
    start.page = intent->files.front().line;
    return start;
  }
  for (const auto *path : named) {
    start.given.push_back(ui::files::normalize(path, base));
  }
  return start;
}
} // namespace

// Viewer [--smoke] [--at file] [file or folder...] | Viewer --settings [--smoke]
int run(int argc, char **argv) {
  if (argc > 1 && std::strcmp(argv[1], "--settings") == 0) {
    return settingsWindow(argc > 2 && std::strcmp(argv[2], "--smoke") == 0);
  }
  bool smoke = false;
  const char *at = nullptr;
  std::vector<const char *> named;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else if (std::strcmp(argv[i], "--at") == 0 && i + 1 < argc) {
      at = argv[++i];
    } else if (argv[i][0] != '-') {
      named.push_back(argv[i]);
    } else {
      std::fprintf(stderr, "Usage: Viewer [--smoke] [--at file] [file or folder...]\n"
                           "       Viewer --settings\n");
      return 1;
    }
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Viewer application(executor, starting(named, at), smoke);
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
