/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Compositor
 *   Desktop Core Program
 **********************************************************/
#include "activation.h"
#include "arrangement.h"
#include "bands.h"
#include "brightness.h"
#include "buffers.h"
#include "clipboard-history.h"
#include "clipboard-pins.h"
#include "cursor-plane.h"
#include "description.h"
#include "display-scale.h"
#include "floating.h"
#include "frame.h"
#include "gestures.h"
#include "gpu-backend.h"
#include "headroom.h"
#include "idle.h"
#include "include/core/SkBitmap.h"
#include "layout.h"
#include "media-players.h"
#include "night.h"
#include "pacing.h"
#include "placements.h"
#include "pointer-acceleration.h"
#include "popup.h"
#include "profile.h"
#include "recovery.h"
#include "restores.h"
#include "scene.h"
#include "seat.h"
#include "selection.h"
#include "shortcuts.h"
#include "statuses.h"
#include "swipe.h"
#include "touchscreen.h"
#include "trusted.h"
#include "wallpaper.h"
#include "window-service.h"
#include "workspace-file.h"
#include "workspaces.h"
#include <applications/catalog.h>
#include <applications/identity.h>
#include <bar/publisher.h>
#include <sys/stat.h>

#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/system.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <base/worker.h>
#include <cmath>
#include <crashreporter.rpc.h>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <display.capnp.h>
#include <display.rpc.h>
#include <display/color.h>
#include <display/edid.h>
#include <drawing/raster.h>
#include <drawing/transition.h>
#include <exception>
#include <functional>
#include <gpu.rpc.h>
#include <gpu/native.h>
#include <icons/cursors.h>
#include <icons/window.h>
#include <keyboard.capnp.h>
#include <keyboard.rpc.h>
#include <limits>
#include <map>
#include <memory>
#include <microphones.capnp.h>
#include <microphones.rpc.h>
#include <open.rpc.h>
#include <optional>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <pointer.capnp.h>
#include <pointer.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <set>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <string_view>
#include <text/utf8.h>
#include <touchpad.capnp.h>
#include <touchpad.rpc.h>
#include <touchscreen.capnp.h>
#include <touchscreen.rpc.h>
#include <tuple>
#include <ui/appearance.h>
#include <ui/fonts.h>
#include <utility>
#include <variant>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/drag.h>
#include <window/insertion.h>
#include <window/keymap.h>

// Owns the display and decides what is on screen. See services/windows.md.
//
// Each client gets its own memory to draw into. Pixels never cross a channel: a client writes to a
// pageset the compositor created and reports the changed rectangle, which is copied to the screen.
//
// Nothing here uses printf. The compositor sits beneath the terminal that printf reaches, so
// printing from here could deadlock. It logs through the Logger like every other service.
namespace {

// The system scale in 120ths, used when settings are unavailable. 240 is two pixels per logical
// unit, also the schema default; this constant is only a fallback for a broken install.
constexpr uint32_t kFallbackScale = 240;

// How long input may stop before the screen blanks, on battery, plugged in and while the session is
// locked, used when the settings are unavailable. They match the schema's defaults.
constexpr uint64_t kFallbackBlankOnBattery = 5 * 60'000'000ull;
constexpr uint64_t kFallbackBlankOnAC = 10 * 60'000'000ull;
constexpr uint64_t kFallbackBlankLocked = 60'000'000ull;

// Microseconds on the monotonic clock, the unit timers and the Idle policy count in.
uint64_t monotonicNow() {
  uint64_t nanoseconds = 0;
  if (desktop::base::clockGet(desktop::Clock::kMonotonic, &nanoseconds) !=
      desktop::SystemCallError::kSuccess) {
    return 0;
  }
  return nanoseconds / 1000;
}
constexpr uint32_t kGpuMemoryHost3d = 2;
constexpr uint32_t kGpuBlobMappable = 1;

using NightSettings = desktop::compositor::night::Settings;

// system.display, read at startup and followed while the compositor runs.
//
// Settings express the scale as a multiplier (2.0 is 200%), while everything below counts in 120ths
// of a logical unit; this class converts between the two.
//
// Missing settings files are not a failure: the schema default applies. /User is published only
// when its volume attaches, so a compositor that starts first uses the system scale until the
// watcher finds the user's file.
class DisplaySettings {
public:
  DisplaySettings() {
    desktop::settings::Diagnostic error;
    store_ = desktop::settings::domain::open({}, "system.display", error);
    if (!store_) {
      desktop::base::logError("Could not read the display settings (%s); composing at %u/120.",
                              error.format().c_str(), kFallbackScale);
      return;
    }
    if (!error.message.empty()) {
      desktop::base::logError("The display settings were not usable (%s); using their defaults.",
                              error.format().c_str());
    }
  }

  // The system scale in 120ths: the shared space's, and that of a display with none of its own and
  // no known size, where it leaves the display room. See services/windows.md, Coordinates and
  // scaling.
  uint32_t scale() const { return store_ ? scaleOf(store_->get("scale")) : kFallbackScale; }

  // The scale a person chose for the display with `identity` (Compositor.outputs' identity) in
  // system.display.displays, in 120ths, if they chose one.
  std::optional<uint32_t> displayScale(const std::string &identity) const {
    const auto *scale = displayValue(identity, "scale");
    if (!scale || !scale->isNumber()) {
      return std::nullopt;
    }
    return scaleOf(scale);
  }

  // The mode a person chose for that display, if they chose one.
  std::optional<desktop::compositor::ChosenMode> displayMode(const std::string &identity) const {
    const auto *mode = displayValue(identity, "mode");
    const auto *width = mode && mode->isObject() ? mode->find("width") : nullptr;
    const auto *height = mode && mode->isObject() ? mode->find("height") : nullptr;
    const auto *refresh = mode && mode->isObject() ? mode->find("refresh") : nullptr;
    if (!width || !height || !width->isNumber() || !height->isNumber()) {
      return std::nullopt;
    }
    desktop::compositor::ChosenMode chosen;
    chosen.width = static_cast<uint32_t>(std::lround(width->asNumber()));
    chosen.height = static_cast<uint32_t>(std::lround(height->asNumber()));
    if (refresh && refresh->isNumber()) {
      chosen.refreshMillihertz = static_cast<uint32_t>(std::lround(refresh->asNumber() * 1000));
    }
    return chosen;
  }

  // What a person chose that display to be taken to show: empty or "automatic" for what its EDID
  // says, a standard space's name, or a profile's (Screen::colorFor). See
  // services/color.md.
  std::string displayColor(const std::string &identity) const {
    const auto *color = displayValue(identity, "color");
    return color && color->isString() ? std::string(color->asString()) : std::string();
  }

  // Whether that display has the variable refresh its mode offers, which a person may turn off.
  bool displayVariableRefresh(const std::string &identity) const {
    const auto *on = displayValue(identity, "variableRefresh");
    return !on || !on->isBoolean() || on->asBoolean();
  }

  // What a person chose of that display's HDR, if they chose.
  desktop::compositor::ChosenHdr displayHdr(const std::string &identity) const {
    const auto *on = displayValue(identity, "hdr");
    const auto *white = displayValue(identity, "hdrWhite");
    desktop::compositor::ChosenHdr chosen;
    if (on && on->isBoolean()) {
      chosen.on = on->asBoolean();
    }
    if (white && white->isNumber() && std::isfinite(white->asNumber())) {
      chosen.white = white->asNumber();
    }
    return chosen;
  }

  // The night light's schedule and warmth (nightLight, nightFrom, nightTo, nightTemperature). A
  // time that is not HH:MM is the schema's default, with a warning.
  NightSettings night() const {
    NightSettings night;
    if (!store_) {
      return night;
    }
    if (const auto *mode = store_->get("nightLight"); mode && mode->isString()) {
      auto name = mode->asString();
      night.mode = name == "sunset"  ? NightSettings::Mode::kSunset
                   : name == "hours" ? NightSettings::Mode::kHours
                                     : NightSettings::Mode::kOff;
    }
    auto minutes = [&](const char *key, int fallback) {
      const auto *time = store_->get(key);
      auto parsed = time && time->isString()
                        ? desktop::compositor::night::minutesOf(time->asString())
                        : std::nullopt;
      if (!parsed) {
        desktop::base::logWarning("system.display.%s is not a time of day as HH:MM; taking "
                                  "%02d:%02d.",
                                  key, fallback / 60, fallback % 60);
      }
      return parsed.value_or(fallback);
    };
    night.from = minutes("nightFrom", night.from);
    night.to = minutes("nightTo", night.to);
    if (const auto *kelvin = store_->get("nightTemperature"); kelvin && kelvin->isNumber()) {
      night.kelvin = kelvin->asNumber();
    }
    return night;
  }

  // The brightness as a percentage, or none when the settings could not be read, which leaves the
  // level firmware set.
  std::optional<double> brightness() const {
    if (!store_) {
      return std::nullopt;
    }
    return brightnessOf(store_->get("brightness"));
  }

  // Calls `rescaled` with the new system scale whenever the saved one changes, `redisplayed`
  // whenever the displays' own settings do, `brightened` with the new percentage whenever the
  // saved brightness does, and `renighted` whenever the night light's settings do, until this is
  // destroyed. The brightness is saved on `files`.
  void follow(desktop::base::Executor &executor, desktop::base::Worker &files,
              std::function<void(uint32_t)> rescaled, std::function<void()> redisplayed,
              std::function<void(double)> brightened, std::function<void()> renighted) {
    if (!store_) {
      return;
    }

    for (const auto *key : {"nightLight", "nightFrom", "nightTo", "nightTemperature"}) {
      store_->subscribe(key, [renighted](std::string_view, const desktop::settings::Value *,
                                         const desktop::settings::Value *) { renighted(); });
    }

    store_->subscribe("displays", [redisplayed = std::move(redisplayed)](
                                      std::string_view, const desktop::settings::Value *,
                                      const desktop::settings::Value *) { redisplayed(); });
    store_->subscribe("scale",
                      [rescaled = std::move(rescaled)](
                          std::string_view, const desktop::settings::Value *,
                          const desktop::settings::Value *after) { rescaled(scaleOf(after)); });
    store_->subscribe("brightness", [brightened = std::move(brightened)](
                                        std::string_view, const desktop::settings::Value *,
                                        const desktop::settings::Value *after) {
      brightened(brightnessOf(after));
    });

    executor_ = &executor;
    files_ = &files;
    watcher_ = std::make_unique<desktop::settings::Watcher>(
        executor, *store_, desktop::settings::Roots{}, "system.display",
        [](const desktop::settings::Diagnostic &error) {
          desktop::base::logError("The display settings were not applied: %s.",
                                  error.format().c_str());
        });
  }

  // Keeps the brightness, a percentage, in the settings, and writes it to the user's file once it
  // has stopped changing for a second, so holding a brightness key or dragging a slider writes the
  // file once. This saves key and RPC changes; Settings writes are followed separately.
  void keep(double percent) {
    if (!store_ || !executor_) {
      return;
    }
    desktop::settings::Diagnostic error;
    if (!store_->set("brightness", desktop::settings::Value(percent), error)) {
      desktop::base::logWarning("The brightness could not be changed: %s.", error.format().c_str());
      return;
    }
    try {
      if (!saveTimer_.valid()) {
        saveTimer_ = desktop::base::Timer::create();
      }
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("Could not make the settings timer (%s); the brightness is not "
                                "saved.",
                                thrown.what());
      return;
    }
    // Arming again moves the deadline a waiting save is bound to.
    saveTimer_.setAfter(std::chrono::microseconds(kSaveDelay));
    if (!saving_) {
      saving_ = true;
      executor_->spawn(saveLater());
    }
  }

private:
  static constexpr uint64_t kSaveDelay = 1'000'000;

  desktop::base::Task saveLater() {
    auto status = co_await desktop::base::Awaitable(*executor_, saveTimer_.handle());
    saving_ = false;
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logError("Waiting to save the brightness failed with %ld.",
                              static_cast<long>(status));
      co_return;
    }
    (void)co_await files_->run([save = store_->saving()] {
      desktop::settings::Diagnostic error;
      if (!save(error)) {
        desktop::base::logWarning("The brightness could not be saved: %s.", error.format().c_str());
      }
    });
  }

  // `key` of the display with `identity`'s entry in system.display.displays, or null.
  const desktop::settings::Value *displayValue(const std::string &identity,
                                               std::string_view key) const {
    const auto *displays = store_ ? store_->get("displays") : nullptr;
    const auto *display = displays && displays->isObject() ? displays->find(identity) : nullptr;
    return display && display->isObject() ? display->find(key) : nullptr;
  }

  static uint32_t scaleOf(const desktop::settings::Value *scale) {
    if (scale == nullptr || !scale->isNumber()) {
      return kFallbackScale;
    }
    return static_cast<uint32_t>(std::lround(scale->asNumber() * 120.0));
  }

  // The schema's percentage. A value that is not a number is the schema's default, the brightest.
  static double brightnessOf(const desktop::settings::Value *percent) {
    return (percent && percent->isNumber() && std::isfinite(percent->asNumber()))
               ? percent->asNumber()
               : 100.0;
  }

  std::unique_ptr<desktop::settings::Store> store_;
  desktop::base::Executor *executor_ = nullptr;
  desktop::base::Worker *files_ = nullptr;
  desktop::base::Timer saveTimer_;
  bool saving_ = false;

  // Declared after the store so it is destroyed first.
  std::unique_ptr<desktop::settings::Watcher> watcher_;
};

// The screen's idle timeouts, system.power's displayOffOnBattery and displayOffOnAC, read at
// startup and followed while the compositor runs. The Power service reads the same domain for when
// to sleep and what the lid does. Missing settings files are not a failure: the schema defaults
// apply.
// The system's time zone, system.time's zone, which places the night light's sunset. Read at
// startup and followed while the compositor runs.
class ZoneSettings {
public:
  ZoneSettings() {
    desktop::settings::Diagnostic error;
    store_ = desktop::settings::domain::open({}, "system.time", error);
    if (!store_) {
      desktop::base::logWarning("Could not read the time settings (%s); the night light has no "
                                "sunset to follow.",
                                error.format().c_str());
    }
  }

  // The zone's name, such as Europe/Paris, or empty.
  std::string zone() const {
    const auto *zone = store_ ? store_->get("zone") : nullptr;
    return zone && zone->isString() ? std::string(zone->asString()) : std::string();
  }

  // Calls `changed` whenever the zone does, until this is destroyed.
  void follow(desktop::base::Executor &executor, std::function<void()> changed) {
    if (!store_) {
      return;
    }
    store_->subscribe("zone", [changed](std::string_view, const desktop::settings::Value *,
                                        const desktop::settings::Value *) { changed(); });
    watcher_ = std::make_unique<desktop::settings::Watcher>(
        executor, *store_, desktop::settings::Roots{}, "system.time",
        [](const desktop::settings::Diagnostic &error) {
          desktop::base::logError("The time settings were not applied: %s.",
                                  error.format().c_str());
        });
  }

private:
  std::unique_ptr<desktop::settings::Store> store_;

  // Declared after the store so it is destroyed first.
  std::unique_ptr<desktop::settings::Watcher> watcher_;
};

// Whether the clipboard keeps a history: system.clipboard's `history`, read at startup and followed
// while the compositor runs. See services/windows.md, Clipboard history.
class ClipboardSettings {
public:
  ClipboardSettings() {
    desktop::settings::Diagnostic error;
    store_ = desktop::settings::domain::open({}, "system.clipboard", error);
    if (!store_) {
      desktop::base::logWarning("Could not read the clipboard settings (%s); it keeps a history.",
                                error.format().c_str());
    }
  }

  bool history() const {
    const auto *history = store_ ? store_->get("history") : nullptr;
    return !history || !history->isBoolean() || history->asBoolean();
  }

  // Calls `changed` whenever the setting does, until this is destroyed.
  void follow(desktop::base::Executor &executor, std::function<void()> changed) {
    if (!store_) {
      return;
    }
    store_->subscribe("history", [changed](std::string_view, const desktop::settings::Value *,
                                           const desktop::settings::Value *) { changed(); });
    watcher_ = std::make_unique<desktop::settings::Watcher>(
        executor, *store_, desktop::settings::Roots{}, "system.clipboard",
        [](const desktop::settings::Diagnostic &error) {
          desktop::base::logError("The clipboard settings were not applied: %s.",
                                  error.format().c_str());
        });
  }

private:
  std::unique_ptr<desktop::settings::Store> store_;

  // Declared after the store so it is destroyed first.
  std::unique_ptr<desktop::settings::Watcher> watcher_;
};

// Whether windows come back after a restart: system.windows' `restore`, read as they would, once
// /User is there with the person's settings. See services/restore.md.
bool restoresWindows() {
  desktop::settings::Diagnostic error;
  auto store = desktop::settings::domain::open({}, "system.windows", error);
  if (!store) {
    desktop::base::logWarning("Could not read the window settings (%s); windows come back.",
                              error.format().c_str());
    return true;
  }
  const auto *restore = store->get("restore");
  return !restore || !restore->isBoolean() || restore->asBoolean();
}

class IdleSettings {
public:
  IdleSettings() {
    desktop::settings::Diagnostic error;
    store_ = desktop::settings::domain::open({}, "system.power", error);
    if (!store_) {
      desktop::base::logError("Could not read the power settings (%s); the screen turns off after "
                              "the default times.",
                              error.format().c_str());
      return;
    }
    if (!error.message.empty()) {
      desktop::base::logError("The power settings were not usable (%s); using their defaults.",
                              error.format().c_str());
    }
  }

  // How long input may stop before the screen blanks, in microseconds, on battery or plugged in.
  // Zero never blanks.
  uint64_t blankAfter(bool onBattery) const {
    return onBattery ? minutes("displayOffOnBattery", kFallbackBlankOnBattery)
                     : minutes("displayOffOnAC", kFallbackBlankOnAC);
  }

  // The same while the session is locked, where it is the shorter. Zero for none of its own.
  uint64_t blankLockedAfter() const { return minutes("idleWhileLocked", kFallbackBlankLocked); }

  // Calls `changed` whenever a saved timeout does, until this is destroyed.
  void follow(desktop::base::Executor &executor, std::function<void()> changed) {
    if (!store_) {
      return;
    }

    for (const auto *key : {"displayOffOnBattery", "displayOffOnAC", "idleWhileLocked"}) {
      store_->subscribe(key, [changed](std::string_view, const desktop::settings::Value *,
                                       const desktop::settings::Value *) { changed(); });
    }

    watcher_ = std::make_unique<desktop::settings::Watcher>(
        executor, *store_, desktop::settings::Roots{}, "system.power",
        [](const desktop::settings::Diagnostic &error) {
          desktop::base::logError("The power settings were not applied: %s.",
                                  error.format().c_str());
        });
  }

private:
  // The saved minutes of `key`, in microseconds.
  uint64_t minutes(const char *key, uint64_t fallback) const {
    auto *saved = store_ ? store_->get(key) : nullptr;
    if (saved == nullptr || !saved->isNumber()) {
      return fallback;
    }
    // The schema bounds the minutes, so the product cannot overflow.
    return static_cast<uint64_t>(std::llround(std::max(saved->asNumber(), 0.0) * 60'000'000.0));
  }

  std::unique_ptr<desktop::settings::Store> store_;

  // Declared after the store so it is destroyed first.
  std::unique_ptr<desktop::settings::Watcher> watcher_;
};

// Which programs given `windows:interrupt` a person has turned off: system.panel's `interrupt`, by
// application, which the Shell adds each program to as it first interrupts. Read at startup and
// followed while the compositor runs. See services/status.md, Who may interrupt.
class InterruptSettings {
public:
  InterruptSettings() {
    desktop::settings::Diagnostic error;
    store_ = desktop::settings::domain::open({}, "system.panel", error);
    if (!store_) {
      desktop::base::logWarning(
          "Could not read which programs may interrupt (%s); all given it may.",
          error.format().c_str());
    }
  }

  bool allows(const std::string &application) const {
    const auto *programs = store_ ? store_->get("interrupt") : nullptr;
    const auto *allowed = programs && programs->isObject() ? programs->find(application) : nullptr;
    return !allowed || !allowed->isBoolean() || allowed->asBoolean();
  }

  // Calls `changed` whenever the setting may have, until this is destroyed.
  void follow(desktop::base::Executor &executor, std::function<void()> changed) {
    if (!store_) {
      return;
    }
    store_->subscribe("interrupt", [changed](std::string_view, const desktop::settings::Value *,
                                             const desktop::settings::Value *) { changed(); });
    watcher_ = std::make_unique<desktop::settings::Watcher>(
        executor, *store_, desktop::settings::Roots{}, "system.panel",
        [](const desktop::settings::Diagnostic &error) {
          desktop::base::logError("Which programs may interrupt was not applied: %s.",
                                  error.format().c_str());
        });
  }

private:
  std::unique_ptr<desktop::settings::Store> store_;

  // Declared after the store so it is destroyed first.
  std::unique_ptr<desktop::settings::Watcher> watcher_;
};

// How mice and touchpads behave: system.mouse and system.touchpad, two domains so the two kinds of
// device are set separately. A mouse, pointing stick or tablet may have settings of its own, by its
// identity, in system.mouse.devices, and takes the domain's own for any its entry leaves out. Read
// at startup and followed while the compositor runs; the readers ask for the current values with
// every batch of reports, so a change applies from the next one.
class InputSettings {
public:
  struct Mouse {
    double speed = 1.0;
    bool acceleration = true;
    bool naturalScrolling = false;
    bool wheelAcceleration = true;
  };

  struct Touchpad {
    double speed = 1.0;
    bool acceleration = true;
    bool tapToClick = true;
    double tapSensitivity = 1.0;
    bool naturalScrolling = true;
  };

  InputSettings() {
    mouseStore_ = open("system.mouse");
    touchpadStore_ = open("system.touchpad");
    read();
  }

  Mouse mouse(std::string_view identity) const {
    auto found = devices_.find(identity);
    return found == devices_.end() ? mouse_ : found->second;
  }
  const Touchpad &touchpad() const { return touchpad_; }

  void follow(desktop::base::Executor &executor) {
    if (mouseStore_) {
      mouseStore_->subscribe("", [this](std::string_view, const desktop::settings::Value *,
                                        const desktop::settings::Value *) { read(); });
      mouseWatcher_ = watch(executor, *mouseStore_, "system.mouse");
    }
    if (touchpadStore_) {
      touchpadStore_->subscribe("", [this](std::string_view, const desktop::settings::Value *,
                                           const desktop::settings::Value *) { read(); });
      touchpadWatcher_ = watch(executor, *touchpadStore_, "system.touchpad");
    }
  }

private:
  static std::unique_ptr<desktop::settings::Store> open(const char *domain) {
    desktop::settings::Diagnostic error;
    auto store = desktop::settings::domain::open({}, domain, error);
    if (!store) {
      desktop::base::logError("Could not read %s (%s); using its defaults.", domain,
                              error.format().c_str());
    } else if (!error.message.empty()) {
      desktop::base::logError("%s was not usable (%s); using its defaults.", domain,
                              error.format().c_str());
    }
    return store;
  }

  static std::unique_ptr<desktop::settings::Watcher>
  watch(desktop::base::Executor &executor, desktop::settings::Store &store, const char *domain) {
    return std::make_unique<desktop::settings::Watcher>(
        executor, store, desktop::settings::Roots{}, domain,
        [domain](const desktop::settings::Diagnostic &error) {
          desktop::base::logError("%s was not applied: %s.", domain, error.format().c_str());
        });
  }

  // A value that is absent or of the wrong kind is the default the struct declares, which matches
  // the schema's, or for a device's entry the domain's own.
  static void number(const desktop::settings::Value *value, double &into) {
    if (value && value->isNumber() && std::isfinite(value->asNumber())) {
      into = value->asNumber();
    }
  }

  static void flag(const desktop::settings::Value *value, bool &into) {
    if (value && value->isBoolean()) {
      into = value->asBoolean();
    }
  }

  static const desktop::settings::Value *at(const desktop::settings::Store *store,
                                            const char *key) {
    return store ? store->get(key) : nullptr;
  }

  // The mouse settings `object` holds, over `into`: the domain's own, or a device's entry.
  static void readMouse(const desktop::settings::Value &object, Mouse &into) {
    number(object.find("speed"), into.speed);
    flag(object.find("acceleration"), into.acceleration);
    flag(object.find("naturalScrolling"), into.naturalScrolling);
    flag(object.find("wheelAcceleration"), into.wheelAcceleration);
  }

  void read() {
    mouse_ = {};
    auto *mouse = mouseStore_.get();
    number(at(mouse, "speed"), mouse_.speed);
    flag(at(mouse, "acceleration"), mouse_.acceleration);
    flag(at(mouse, "naturalScrolling"), mouse_.naturalScrolling);
    flag(at(mouse, "wheelAcceleration"), mouse_.wheelAcceleration);

    devices_.clear();
    const auto *devices = at(mouse, "devices");
    if (devices && devices->isObject()) {
      for (const auto &[identity, entry] : devices->asObject()) {
        auto device = mouse_;
        if (entry.isObject()) {
          readMouse(entry, device);
        }
        devices_.emplace(identity, device);
      }
    }

    touchpad_ = {};
    auto *touchpad = touchpadStore_.get();
    number(at(touchpad, "speed"), touchpad_.speed);
    flag(at(touchpad, "acceleration"), touchpad_.acceleration);
    flag(at(touchpad, "tapToClick"), touchpad_.tapToClick);
    number(at(touchpad, "tapSensitivity"), touchpad_.tapSensitivity);
    flag(at(touchpad, "naturalScrolling"), touchpad_.naturalScrolling);
  }

  Mouse mouse_;
  // The devices with entries of their own, by identity, each complete.
  std::map<std::string, Mouse, std::less<>> devices_;
  Touchpad touchpad_;
  std::unique_ptr<desktop::settings::Store> mouseStore_;
  std::unique_ptr<desktop::settings::Store> touchpadStore_;

  // Declared after the stores so they are destroyed first.
  std::unique_ptr<desktop::settings::Watcher> mouseWatcher_;
  std::unique_ptr<desktop::settings::Watcher> touchpadWatcher_;
};

// The sound keys the compositor keeps from windows.
enum class SoundKey { kVolumeDown, kVolumeUp, kMute, kMicrophoneMute };

// A service that sound keys act on, opened at the first of them, and again if it ended since the
// last, which starts it again (see library/loader.md#when-a-service-ends), rather than failing a
// key to find out.
template <typename Interface> class KeyedService {
public:
  KeyedService(desktop::base::Executor &executor, const char *name)
      : executor_(executor), name_(name) {}

  desktop::base::Async<desktop::SystemCallError> open() {
    if (client_ && desktop::base::connectionLost(*transport_)) {
      close();
    }
    if (!client_) {
      auto opened = co_await desktop::base::openService(executor_, name_);
      if (!opened.ok()) {
        co_return opened.status();
      }
      transport_ = std::make_unique<desktop::base::rpc::Client>(
          executor_, opened.handles.service.take(), Interface::kInterfaceId);
      client_ = std::make_unique<typename Interface::Client>(*transport_);
      transport_->start();
    }
    co_return desktop::SystemCallError::kSuccess;
  }

  // Once open succeeded.
  typename Interface::Client &client() { return *client_; }

  void close() {
    client_.reset();
    if (transport_) {
      transport_->stop();
      transport_.reset();
    }
  }

private:
  desktop::base::Executor &executor_;
  const char *name_;
  std::unique_ptr<desktop::base::rpc::Client> transport_;
  std::unique_ptr<typename Interface::Client> client_;
};

// Sends the volume keys' steps and the mute keys' toggles one at a time in keyboard order. The
// services own the current values, so a repeat or a concurrent slider change cannot be lost to a
// stale read.
class SoundKeys {
public:
  explicit SoundKeys(desktop::base::Executor &executor)
      : executor_(executor), audio_(executor, "audio"),
        microphones_(executor, "microphone.control") {}

  void press(SoundKey key) {
    // Bound input buffered while opening a service or waiting for a reply.
    if (pending_.size() == 64) {
      return;
    }
    pending_.push_back(key);
    if (!sending_) {
      sending_ = true;
      executor_.spawn(send());
    }
  }

private:
  desktop::base::Task send() {
    while (!pending_.empty()) {
      auto key = pending_.front();
      pending_.pop_front();
      auto microphone = key == SoundKey::kMicrophoneMute;
      auto status = microphone ? co_await toggleMicrophone() : co_await change(key);
      if (status != desktop::SystemCallError::kSuccess) {
        desktop::base::logWarning("Changing the %s for a key failed with %ld.",
                                  microphone ? "microphone's mute" : "volume",
                                  static_cast<long>(status));
        // A later key can open the service again. Do not replay a change whose completion is
        // uncertain.
        pending_.clear();
        if (microphone) {
          microphones_.close();
        } else {
          audio_.close();
        }
      }
    }
    sending_ = false;
  }

  desktop::base::Async<desktop::SystemCallError> change(SoundKey key) {
    auto opened = co_await audio_.open();
    if (opened != desktop::SystemCallError::kSuccess) {
      co_return opened;
    }
    if (key == SoundKey::kMute) {
      co_return (co_await audio_.client().toggleMasterMutedRequest().send()).status();
    }
    auto request = audio_.client().stepMasterVolumeRequest();
    request.setUp(key == SoundKey::kVolumeUp);
    co_return (co_await request.send()).status();
  }

  desktop::base::Async<desktop::SystemCallError> toggleMicrophone() {
    auto opened = co_await microphones_.open();
    if (opened != desktop::SystemCallError::kSuccess) {
      co_return opened;
    }
    co_return (co_await microphones_.client().toggleMutedRequest().send()).status();
  }

  desktop::base::Executor &executor_;
  std::deque<SoundKey> pending_;
  bool sending_ = false;
  KeyedService<desktop::rpc::Audio> audio_;
  KeyedService<desktop::rpc::MicrophoneControl> microphones_;
};

// The compositor's window management and editing bindings. See services/windows.md for the keys and
// behavior.
desktop::compositor::Shortcuts makeShortcuts() {
  using desktop::compositor::Command;
  using desktop::compositor::Modifier;
  auto code = [](::Key key) { return static_cast<uint16_t>(key); };

  desktop::compositor::Shortcuts shortcuts({code(::Key::LEFT_SUPER), code(::Key::RIGHT_SUPER)},
                                           {code(::Key::LEFT_SHIFT), code(::Key::RIGHT_SHIFT)},
                                           {code(::Key::LEFT_CONTROL), code(::Key::RIGHT_CONTROL)},
                                           {code(::Key::LEFT_ALT), code(::Key::RIGHT_ALT)});
  shortcuts.bind(code(::Key::C), Modifier::kNone, Command::kCopy);
  shortcuts.bind(code(::Key::X), Modifier::kNone, Command::kCut);
  shortcuts.bind(code(::Key::V), Modifier::kNone, Command::kPaste);
  shortcuts.bind(code(::Key::A), Modifier::kNone, Command::kSelectAll);
  shortcuts.bind(code(::Key::O), Modifier::kShift, Command::kPlumb);
  shortcuts.bind(code(::Key::Q), Modifier::kNone, Command::kClose);
  shortcuts.bind(code(::Key::PAGE_DOWN), Modifier::kNone, Command::kNextTab);
  shortcuts.bind(code(::Key::PAGE_UP), Modifier::kNone, Command::kPreviousTab);
  shortcuts.bind(code(::Key::LEFT), Modifier::kShift, Command::kMoveLeft);
  shortcuts.bind(code(::Key::RIGHT), Modifier::kShift, Command::kMoveRight);
  shortcuts.bind(code(::Key::UP), Modifier::kShift, Command::kMoveUp);
  shortcuts.bind(code(::Key::DOWN), Modifier::kShift, Command::kMoveDown);
  shortcuts.bind(code(::Key::LEFT), Modifier::kNone, Command::kFocusLeft);
  shortcuts.bind(code(::Key::RIGHT), Modifier::kNone, Command::kFocusRight);
  shortcuts.bind(code(::Key::UP), Modifier::kNone, Command::kFocusUp);
  shortcuts.bind(code(::Key::DOWN), Modifier::kNone, Command::kFocusDown);
  shortcuts.bind(code(::Key::ENTER), Modifier::kNone, Command::kFullScreen);
  shortcuts.bind(code(::Key::SPACE), Modifier::kNone, Command::kLauncher);
  // What a Copilot key sends: the key presses Super and Shift itself.
  shortcuts.bind(code(::Key::F23), Modifier::kShift, Command::kLauncher);
  shortcuts.bindWithoutSuper(code(::Key::LAUNCHER), Modifier::kNone, Command::kLauncher);
  shortcuts.bind(code(::Key::V), Modifier::kShift, Command::kClipboard);
  shortcuts.bind(code(::Key::SPACE), Modifier::kControl, Command::kEmoji);
  shortcuts.bind(code(::Key::M), Modifier::kNone, Command::kMenu);
  shortcuts.bind(code(::Key::COMMA), Modifier::kNone, Command::kSettings);
  shortcuts.bind(code(::Key::PERIOD), Modifier::kNone, Command::kFloat);
  shortcuts.bind(code(::Key::SEMICOLON), Modifier::kNone, Command::kStatus);
  shortcuts.bind(code(::Key::J), Modifier::kNone, Command::kHints);
  shortcuts.bind(code(::Key::L), Modifier::kNone, Command::kLock);
  shortcuts.bind(code(::Key::ESCAPE), Modifier::kNone, Command::kReleaseCapture);
  shortcuts.bind(code(::Key::ESCAPE), Modifier::kShift, Command::kReleaseCapture);

  // The digits are consecutive in the Key enum, 1 to 9 for the first nine workspaces.
  for (uint32_t position = 0; position < 9; ++position) {
    auto digit = static_cast<uint16_t>(code(::Key::DIGIT1) + position);
    shortcuts.bind(digit, Modifier::kNone, Command::kShowWorkspace, position);
    shortcuts.bind(digit, Modifier::kShift, Command::kSendToWorkspace, position);
  }
  shortcuts.bindWithoutSuper(code(::Key::LEFT), Modifier::kControl, Command::kPreviousWorkspace);
  shortcuts.bindWithoutSuper(code(::Key::RIGHT), Modifier::kControl, Command::kNextWorkspace);
  shortcuts.bind(code(::Key::LEFT), Modifier::kShift | Modifier::kControl,
                 Command::kCarryToPreviousWorkspace);
  shortcuts.bind(code(::Key::RIGHT), Modifier::kShift | Modifier::kControl,
                 Command::kCarryToNextWorkspace);
  shortcuts.bind(code(::Key::D), Modifier::kControl, Command::kNewWorkspace);
  shortcuts.bind(code(::Key::DELETE), Modifier::kControl, Command::kDeleteWorkspace);
  shortcuts.bind(code(::Key::LEFT), Modifier::kAlt, Command::kWorkspaceToLeft);
  shortcuts.bind(code(::Key::RIGHT), Modifier::kAlt, Command::kWorkspaceToRight);
  shortcuts.bind(code(::Key::UP), Modifier::kAlt, Command::kWorkspaceToUp);
  shortcuts.bind(code(::Key::DOWN), Modifier::kAlt, Command::kWorkspaceToDown);
  shortcuts.bind(code(::Key::DIGIT1), Modifier::kAlt, Command::kScreenshotScreen);
  shortcuts.bind(code(::Key::DIGIT2), Modifier::kAlt, Command::kScreenshotWindow);
  shortcuts.bind(code(::Key::DIGIT3), Modifier::kAlt, Command::kScreenshotSelection);
  return shortcuts;
}

// The height the panel's surface is given before the text grows, in logical units, and taken from
// the tiled area: the shell's 22-unit controls with 3 above and below and a one-unit rule. The
// controls grow with the UI font (Screen::panelHeight_). See apps/shell/README.md.
constexpr uint32_t kPanelHeight = 29;

// The panel's height for `appearance`'s UI font: kPanelHeight, and the growth its controls take.
uint32_t panelHeightFor(const desktop::ui::Appearance &appearance) {
  auto family = desktop::ui::installedFamily(appearance.ui, desktop::ui::Appearance{}.ui);
  return kPanelHeight + static_cast<uint32_t>(desktop::ui::textGrowth(family, appearance.ui.size));
}

// How long an output's display may be away before its workspaces go to the first output, since some
// monitors drop hot plug detect when they go to standby.
constexpr uint64_t kDarkHold = 2'000'000;

// How often a hidden tab's commits are answered at most: often enough that a terminal's output is
// current when its tab is shown, rarely enough that an animation behind another tab costs nothing.
constexpr uint64_t kHiddenInterval = 1'000'000;

// How late the wakeup for a hidden tab may fire.
constexpr uint64_t kHiddenSlack = 10'000;

// How long a commit may wait for its answer before the compositor logs it. A hidden or dark
// window's is answered within kHiddenInterval, and a client waiting this long for one has most
// likely stopped drawing: a Vulkan swapchain's acquire waits for it without end.
constexpr auto kStaleCommit = std::chrono::seconds(5);

// How late the idle timer may fire. Blanking a second late is unnoticeable, and the slack lets the
// wakeup share an interrupt with other timers.
constexpr uint64_t kIdleSlack = 1'000'000;

// How late showing the workspace a dragged window is held over may be, which is not noticed.
constexpr uint64_t kSpringSlack = 20'000;

// How long a Super key is held alone before the panel is told to show the guide to the keys, and
// how late that may be. Long enough that a Super key pressed for a shortcut never shows it.
constexpr uint64_t kGuideDelay = 750'000;
constexpr uint64_t kGuideSlack = 20'000;

// How long the pointer rests on a tab before its status's line is shown beneath it, as the toolkit
// has a tooltip wait, and how late that may be.
constexpr uint64_t kTipDelay = 500'000;
constexpr uint64_t kTipSlack = 20'000;

// How the guide to the keys writes a key the compositor binds, as library/ui/commands.md writes
// chords.
std::string keyName(uint16_t code) {
  auto key = static_cast<::Key>(code);
  auto letter = static_cast<uint16_t>(::Key::A), digit = static_cast<uint16_t>(::Key::DIGIT1);
  if (key >= ::Key::A && key <= ::Key::Z) {
    return std::string(1, static_cast<char>('A' + (code - letter)));
  }
  if (key >= ::Key::DIGIT1 && key <= ::Key::DIGIT9) {
    return std::string(1, static_cast<char>('1' + (code - digit)));
  }
  switch (key) {
  case ::Key::COMMA:
    return ",";
  case ::Key::PERIOD:
    return ".";
  case ::Key::SEMICOLON:
    return ";";
  case ::Key::SPACE:
    return "Space";
  case ::Key::ENTER:
    return "Enter";
  case ::Key::ESCAPE:
    return "Escape";
  case ::Key::DELETE:
    return "Delete";
  case ::Key::PAGE_UP:
    return "Page Up";
  case ::Key::PAGE_DOWN:
    return "Page Down";
  case ::Key::LEFT:
    return "Left";
  case ::Key::RIGHT:
    return "Right";
  case ::Key::UP:
    return "Up";
  case ::Key::DOWN:
    return "Down";
  default:
    return "?";
  }
}

// What the compositor's keys do, as the guide to the keys says it, in the order it shows them.
// Where one entry stands for several keys, as the four arrows that focus beside, the nine digits
// that show a workspace or a pair that go both ways, `keys` names them, and the command's first
// binding gives the modifiers.
struct DesktopKeyTitle {
  desktop::compositor::Command command;
  const char *title;
  const char *keys = nullptr;
};
constexpr DesktopKeyTitle kDesktopKeys[] = {
    {desktop::compositor::Command::kLauncher, "Launcher"},
    {desktop::compositor::Command::kClipboard, "Clipboard history"},
    {desktop::compositor::Command::kEmoji, "Emoji"},
    {desktop::compositor::Command::kMenu, "Window menu"},
    {desktop::compositor::Command::kStatus, "Most urgent status, then the next"},
    {desktop::compositor::Command::kHints, "Label the controls"},
    {desktop::compositor::Command::kSettings, "Application settings"},
    {desktop::compositor::Command::kCopy, "Copy, cut, paste", "C, X, V"},
    {desktop::compositor::Command::kSelectAll, "Select all"},
    {desktop::compositor::Command::kPlumb, "Open the selection"},
    {desktop::compositor::Command::kClose, "Close the window"},
    {desktop::compositor::Command::kFullScreen, "Fullscreen"},
    {desktop::compositor::Command::kFloat, "Float the window"},
    {desktop::compositor::Command::kFocusLeft, "Focus a neighboring window", "Arrows"},
    {desktop::compositor::Command::kMoveLeft, "Move the window", "Arrows"},
    {desktop::compositor::Command::kNextTab, "Next or previous tab", "Page Down, Up"},
    {desktop::compositor::Command::kShowWorkspace, "Show a workspace", "1\u20139"},
    {desktop::compositor::Command::kSendToWorkspace, "Send the window there", "1\u20139"},
    {desktop::compositor::Command::kNextWorkspace, "Next or previous workspace", "Right, Left"},
    {desktop::compositor::Command::kCarryToNextWorkspace, "Carry the window", "Right, Left"},
    {desktop::compositor::Command::kNewWorkspace, "New workspace"},
    {desktop::compositor::Command::kDeleteWorkspace, "Delete the workspace"},
    {desktop::compositor::Command::kWorkspaceToLeft, "Move the workspace", "Arrows"},
    {desktop::compositor::Command::kScreenshotScreen, "Screenshot of the screen"},
    {desktop::compositor::Command::kScreenshotWindow, "Screenshot of the window"},
    {desktop::compositor::Command::kScreenshotSelection, "Screenshot of a selection"},
    {desktop::compositor::Command::kReleaseCapture, "Release keyboard capture"},
    {desktop::compositor::Command::kLock, "Lock the screen"},
};

// Caption text for a font at a scale, or null if its family is not installed, which callers must
// handle. Without it the compositor still draws windows, borders and buttons, but not caption text.
std::unique_ptr<desktop::drawing::Text> openTitle(const std::string &family,
                                                  const desktop::ui::Font &font, uint32_t scale) {
  if (family.empty()) {
    return nullptr;
  }

  // Scaled by screen density, like every other frame measurement.
  return desktop::drawing::Text::open(family, font.bold,
                                      desktop::window::emPixels(font.size, scale));
}

// Draws `titles`, and the characters most titles are made of, where nobody sees them, so what that
// reads is in memory when a caption draws them: ICU's data, the fonts and their glyphs. The fonts
// are the process's, so it is for a worker.
void loadFontsOf(const std::vector<std::string> &titles, const std::string &family,
                 const desktop::ui::Font &font, uint32_t scale) {
  // As much of a title as any caption is wide enough to show.
  constexpr int32_t kWidest = 4096;

  auto text = openTitle(family, font, scale);
  if (!text) {
    return;
  }
  auto draw = [&](std::string_view title) {
    const auto &metrics = text->metrics();
    auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(
        std::clamp(text->measure(title), 1, kWidest), static_cast<int>(metrics.lineHeight)));
    if (surface) {
      text->draw(*surface->getCanvas(), title, 0, static_cast<int32_t>(metrics.ascent),
                 SK_ColorBLACK);
    }
  };
  std::string common;
  for (char character = ' '; character <= '~'; ++character) {
    common += character;
  }
  draw(common + "…");
  for (const auto &title : titles) {
    draw(title);
  }
}

using desktop::compositor::Chrome;
using desktop::compositor::Delivery;
using desktop::compositor::Layout;
using desktop::compositor::Part;
using desktop::compositor::Placement;
using desktop::compositor::Rectangle;
using desktop::compositor::Scene;
using desktop::compositor::Seat;

using desktop::compositor::WindowService;

// Converts a dragged edge from output pixels to a logical coordinate. Signed, since a drag can go
// past the left or top of the screen; the layout clamps it.
int32_t logicalPoint(int32_t pixels, uint32_t scale) {
  auto magnitude = static_cast<int32_t>(
      desktop::compositor::logicalFor(static_cast<uint32_t>(pixels < 0 ? -pixels : pixels), scale));
  return pixels < 0 ? -magnitude : magnitude;
}

// Who a new window's program is (Screen::createWindow): to the focus, the programs that launched
// it, nearest first, and whether it holds `windows:desktop`.
struct WindowOpener {
  std::vector<uint64_t> launchers;
  bool desktop = false;

  // Whether it was given `windows:interrupt`, so its window's status may interrupt a person.
  bool interrupts = false;

  // Whether it was opened as itself, and so may say how it comes back to its windows.
  bool kept = false;
};

// The screen and everything on it.
//
// One per program, since there is one display. Beyond the two pure classes, it holds the
// framebuffer, the device, the GPU backend where there is one, and the windows as objects. It is
// also what window buffers are made by, since which kind a window gets follows the backend.
class Screen : public desktop::compositor::Buffers, public desktop::compositor::ClipboardHost {
  // One output composed onto, declared here so that the name means it, rather than the geometry in
  // frame.h, throughout the class. See its definition below.
  struct Output;

public:
  // The client process a window's buffers are charged to; see Compositor.createWindow.
  using Payer = std::shared_ptr<const desktop::base::Process>;

  // Both defined out of line, since a vector of windows cannot be destroyed where WindowService is
  // incomplete. The two classes refer to each other: a window commits to the screen, and the screen
  // configures windows.
  // `files` reads and writes what the compositor keeps on the user volume. It must outlive this.
  Screen(desktop::base::Executor &executor, desktop::base::Worker &files, uint32_t scale,
         desktop::ui::Appearance appearance);
  ~Screen();

  // The first output, `identifier` of the display, whose connector is `connector`: its mode and
  // framebuffer read before anything else runs. False, with the reason logged, if it cannot be.
  bool attach(desktop::rpc::Output::Client &display, uint32_t identifier, std::string connector);

  // The first output's new mode, as modeChanged takes it.
  bool firstModeChanged(uint32_t width, uint32_t height, uint32_t stride) {
    return modeChanged(out(), width, height, stride);
  }
  void serve(desktop::rpc::Output::Client &display) { out().display = &display; }

  // Follows the display's outputs for as long as it runs: one whose display is connected is lit at
  // its preferred mode, the first output again when its display comes back, and each other output
  // composed onto once lit. `engine` must outlive this. See services/windows.md.
  void followOutputs(desktop::rpc::Display::Client &engine);

  // Composes on the GPU from here on where it can, and says which it chose. Called once, after
  // attach() and before any window exists. On the GPU, the executor must then run with main()'s
  // stray packet handler whenever a pass may have presented, since that is how the backend reports
  // presents reaching the screen. See services/windows.md, Backends.
  void chooseBackend();

  std::optional<desktop::compositor::WindowMemory>
  make(uint32_t width, uint32_t height, bool translucent, std::string &why) override;
  std::optional<desktop::compositor::WindowMemory>
  makeSamples(uint32_t width, uint32_t height, const desktop::compositor::Samples &samples,
              std::string &why) override;
  desktop::compositor::Drawn drawn(const desktop::compositor::WindowMemory &memory,
                                   const Scene &scene) override;
  std::optional<desktop::compositor::WindowMemory>
  attach(desktop::base::Channel resource, desktop::base::Channel chroma,
         const desktop::compositor::GpuLayout &layout, std::string &why,
         desktop::SystemCallError &error) override;

  bool valid() const { return out().pixels != nullptr; }
  uint32_t scale() const { return scale_; }
  uint32_t generation() const { return out().generation; }

  // What a window of the program `program`, as the Loader names it, is for when it asks to be for
  // `entry` (Compositor.createWindow's `entry`): that entry, if the program keeps it, named as
  // applications::entryIdentity names one, and otherwise the program. See services/windows.md,
  // Where windows go back to.
  std::string applicationFor(const std::string &program, const std::string &entry);

  // What the places of such a window are remembered by: `entry`'s identity whether or not the
  // program keeps it, so windows of unlike things a program shows do not go back where each other
  // were. It only divides the program's own places, and is the program where `entry` is empty,
  // longer than kMostPlacedAs bytes or not UTF-8.
  static std::string placedAs(const std::string &program, std::string_view entry);
  static constexpr size_t kMostPlacedAs = 128;

  // Creates a window and returns its channel, or an invalid handle on failure. The title is shown
  // only in the window's frame. `application` is the Loader's name for the program the window is
  // for, or the entry's identity for a window of an entry it keeps (applicationFor), which decides
  // where it opens; see Workspaces::open. A `parent` makes the window a dialog
  // of it: floating, centered over it, and modal to it, or with `modeless` neither modal nor ever
  // focused. `popupOwner` instead links an undecorated overlay to its anchor owner, without making
  // it modal. See Window.dialog and Window.popup.
  //
  // `payer` is the client process its buffers are charged to, which its dialogs and popups share.
  // `presentation` is how a tiled window asks to open, which Workspaces::open decides.
  // A HUD surface's placement and requested content size, in logical units; see Window.hud.
  struct Hud {
    desktop::compositor::HudPlace place = desktop::compositor::HudPlace::kLauncher;
    uint32_t width = 0;
    uint32_t height = 0;
    // For kOver, the window it lies over.
    uint32_t over = 0;
    // For kCaret, the window it types into, whose keyboard it borrows and without which it closes,
    // or zero for none; and where that window's caret was as it opened, in the logical units every
    // output shares, or empty. It stays there while what it types moves the caret.
    uint32_t into = 0;
    Rectangle caret = {};

    bool toast() const { return desktop::compositor::isToast(place); }
  };

  // `hud`, when given, makes the overlay a HUD surface at `popup`, its area; see openHud. `menu`
  // makes an owned popup its owner's menu, which takes setSize; see openMenu.
  //
  // `dragIcon` makes the overlay the icon of the drag under way, at `popup`, which follows the
  // pointer until the drag ends; see startDrag.
  //
  // `placement` puts a tiled window where a drag of `session`'s that carried a window left a
  // place (Compositor.createWindow's `placement`); see placeAt.
  //
  // `opener` says who launched the program and whether it is the desktop's, which decide whether
  // the window takes the focus as it opens (Activations::takesFocus); a dialog or popup has its
  // opener's.
  //
  // `placedAs` is what a tiled window's places are remembered by, where that is not `application`.
  // `waking` is the sleeping window this one is, in place of one of its own.
  desktop::ChannelHandle
  createWindow(std::string title, ::WindowRole role, std::string application, uint64_t session,
               Payer payer, uint32_t parent = 0, uint32_t popupOwner = 0, Rectangle popup = {},
               bool tooltip = false, ::Presentation presentation = ::Presentation::NORMAL,
               const Hud *hud = nullptr, bool menu = false, bool dragIcon = false,
               bool modeless = false, uint32_t panelOutput = 0, uint32_t placement = 0,
               const WindowOpener &opener = {}, const std::string &placedAs = {},
               uint32_t waking = 0);

  // Drag and drop (services/windows.md, Drag and drop). startDrag handles Window.drag from
  // `window`, of `application`'s, whose buffers `payer` pays for: the seat carries the drag, the
  // screen holds its items until a drop hands them to the window it lands on, and an icon size
  // makes `icon` a window drawn under the pointer, its hotspot on the pointer's tip. `carries`
  // says the drag carries a window (services/windows.md, Carrying a window). False with `error`
  // set for a drag that cannot start. acceptDrag and cancelDrag handle Window.acceptDrag and
  // Window.cancelDrag; dropped is what the last drop on `window` holds, or null.
  bool startDrag(uint32_t window, std::string application, uint64_t session, Payer payer,
                 std::shared_ptr<const desktop::compositor::Clip> items,
                 std::vector<desktop::window::DragFile> files, uint8_t actions, uint32_t iconWidth,
                 uint32_t iconHeight, uint32_t hotspotX, uint32_t hotspotY, bool carries,
                 desktop::ChannelHandle &icon, desktop::SystemCallError &error);
  bool acceptDrag(uint32_t window, uint8_t action, desktop::SystemCallError &error);
  std::shared_ptr<const desktop::compositor::Clip> dropped(uint32_t window) const {
    return window && window == dropTarget_ ? dropItems_ : nullptr;
  }
  // dropped, once the files the drop carried have been given to the program that drew `window`,
  // or failed to be.
  desktop::base::Async<std::shared_ptr<const desktop::compositor::Clip>>
  droppedOnceGiven(uint32_t window);
  // Ends the drag under way without a drop: any drag for zero, or only one `source` started.
  void cancelDrag(uint32_t source = 0);

  // Handles Window.place for `window`, a tiled window of the program `session`: moves it where the
  // drag `placement` names left it. kNotFound for a placement the program does not hold.
  desktop::SystemCallError placeWindow(uint32_t window, uint64_t session, uint32_t placement);

  desktop::ChannelHandle openPopup(uint32_t owner, std::string application, uint64_t session,
                                   Payer payer, int32_t &x, int32_t &y, uint32_t aw, uint32_t ah,
                                   uint32_t &width, uint32_t &height, bool tooltip,
                                   ::PopupPlacement placement, desktop::SystemCallError &error);

  // What a popup asked for, by Window.popup or Window.placePopup: its anchor in its owner's logical
  // content coordinates, its logical size and the side of the anchor it goes on.
  struct PopupRequest {
    int32_t x = 0;
    int32_t y = 0;
    uint32_t anchorWidth = 0;
    uint32_t anchorHeight = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    ::PopupPlacement placement = ::PopupPlacement::BELOW;
  };

  // Where a popup goes for `request` from an owner whose content is `content`, on output `key`, in
  // the logical units every output shares, or nothing for an anchor outside that content.
  std::optional<Rectangle> popupAreaFor(uint32_t key, const Rectangle &content,
                                        const PopupRequest &request) const;

  // Withdraws `owner`'s shown interactive popup, or its tooltip, for one taking its place, and asks
  // it to close. The popups it opened go at the next arrangement. A hidden popup is not replaced.
  void replacePopup(uint32_t owner, bool tooltip);

  // Handles Window.placePopup and Window.setPopupShown on a popup Window.popup opened. `x`, `y`,
  // `width` and `height` become its rectangle in its owner's content coordinates.
  bool placePopup(uint32_t popup, const PopupRequest &request, int32_t &x, int32_t &y,
                  uint32_t &width, uint32_t &height, desktop::SystemCallError &error);
  bool showPopup(uint32_t popup, bool shown, int32_t &x, int32_t &y, uint32_t &width,
                 uint32_t &height, desktop::SystemCallError &error);

  // Opens a HUD surface of the panel, for Window.hud, on the current output: `width` and `height`
  // become the granted size and `x` and `y` its place, in the logical units every output shares. A
  // passive one is kept out of the seat as a tooltip is; an interactive one remembers who had
  // focus, and takes it as it opens unless it is a notification.
  desktop::ChannelHandle openHud(std::string application, uint64_t session, Payer payer,
                                 uint32_t &width, uint32_t &height, ::HudPlacement placement,
                                 bool interactive, uint32_t over, int32_t &x, int32_t &y,
                                 desktop::SystemCallError &error);

  // A HUD surface's area for a content size on output `key`, placed below the panel unless a
  // fullscreen window hides it, or the content of the window it lies over, which is empty while
  // that window is gone or off screen.
  Rectangle hudArea(const Hud &hud, uint32_t key);

  // Where a window last said its caret is (Window.setCaret), in the logical units every output
  // shares, or empty if it has none in view.
  Rectangle caretOf(uint32_t window);

  // Handles Window.setSize on a HUD surface: places it again at the new size, granted in `width`
  // and `height`. False for any other window.
  bool resizeHud(uint32_t window, uint32_t &width, uint32_t &height);

  // Opens `owner`'s menu, for Window.menu: a popup of `width` by `height` logical units placed
  // below the owner's caption icon. They become the granted size, and `x` and `y` its place in the
  // owner's content coordinates. Refused as Window.popup refuses an interactive popup.
  desktop::ChannelHandle openMenu(uint32_t owner, std::string application, uint64_t session,
                                  Payer payer, uint32_t &width, uint32_t &height, int32_t &x,
                                  int32_t &y, desktop::SystemCallError &error);

  // Where a menu of a content size goes for its owner on output `key`, in the logical units every
  // output shares: its top left corner at the left of the owner's caption icon and the bottom of
  // its caption, or the owner's content's top left without a caption, held inside the output as a
  // popup is.
  Rectangle menuArea(uint32_t key, const Rectangle &anchor, uint32_t width, uint32_t height) const;

  // Handles Window.setSize on a menu, as resizeHud does on a HUD surface.
  bool resizeMenu(uint32_t window, uint32_t &width, uint32_t &height);

  // Whether a trusted window is open, which keeps another from opening. See WindowRole.trusted.
  bool trustedOpen() const { return trusted_ != 0; }

  // Whether a lock screen is open, which keeps another from opening. See WindowRole.lock.
  bool lockOpen() const { return lockWindow_ != 0; }

  // The locked session: locking and unlocking it, and Compositor.locked. See services/windows.md,
  // The locked session.
  void lockSession();
  void unlockSession();
  void locked(desktop::rpc::Compositor::LockedContext context);
  void answerLocked();

  // The programs holding the display (Compositor.holdDisplay), from the connection `from`, and
  // Compositor.displayHolders. followDisplayHolders notices which of them show a window, which
  // holds the screen lit while any does; arrange calls it, since that is where windows come and go
  // from the screen. See services/windows.md, Display blanking.
  void holdDisplay(std::vector<uint64_t> sessions, const desktop::base::rpc::Server *from);
  void displayHolders(desktop::rpc::Compositor::DisplayHoldersContext context);
  void followDisplayHolders();

  // Gives each program the band its windows put it in (processSetBand), and wakes itself when a
  // hidden program is due to be long hidden. See services/windows.md#program-bands.
  void rankPrograms();
  desktop::base::Task wakeBands();
  void answerDisplayHolders();

  // A trusted window's area for a content size, in logical units, centered on output `key`.
  Rectangle trustedArea(uint32_t width, uint32_t height, uint32_t key) const;

  // Handles Window.setSize on the trusted window, as resizeHud does on a HUD surface.
  bool resizeTrusted(uint32_t window, uint32_t &width, uint32_t &height);

  // Whether a window is a HUD surface, which no workspace or fullscreen window hides.
  bool isHud(uint32_t window) {
    const auto *entry = entryFor(window);
    return entry && entry->hud;
  }

  // The dialog that takes a window's presses and focus, the newest open over it and then the newest
  // over that, or zero if it has none. A modeless dialog takes neither.
  uint32_t dialogOf(uint32_t window);
  bool isDialog(uint32_t window) {
    const auto *entry = entryFor(window);
    return entry && entry->parent;
  }

  // Focuses a window, or the dialog open over it, raises it if it floats, and redraws the frames.
  // A modeless dialog is never focused: its parent is instead.
  void focus(uint32_t window);

  // Raises a floating window, then its modeless dialogs, which stay above the window whose things
  // they show. Whether anything moved.
  bool raise(desktop::compositor::Floating &floating, uint32_t window);

  // Whether a window belongs to an owner through dialog or popup ancestry. Fullscreen retains
  // only the target and these owned surfaces, hiding independent overlays such as shell menus.
  bool belongsTo(uint32_t window, uint32_t owner);

  // Whether `window` stays shown, and may be focused, while `fullscreen` is fullscreen: it belongs
  // to it, or `fullscreen` is a modeless dialog and it belongs to the dialog's parent, which keeps
  // the keyboard beneath it.
  bool under(uint32_t window, uint32_t fullscreen);

  // Whether `window` is a popup `owner` opened, or a popup of one of its popups.
  bool ownsPopup(uint32_t owner, uint32_t window);

  // Whether the focus is in a window, a dialog of its or a popup of either.
  bool focusIsIn(uint32_t window) {
    const auto *focused = entryFor(seat_.focus());
    return focused && rootOf(focused->popupRoot ? focused->popupRoot : seat_.focus()) == window;
  }

  // Whether an owner may open an interactive popup or menu: it has focus, or owns the popup that
  // has, as a menu with its submenu focused may replace that submenu.
  bool focusedFor(uint32_t owner) {
    auto focused = seat_.focus();
    return focused == owner || ownsPopup(owner, focused);
  }

  // Withdraws a popup that lost focus, and each popup it belongs to, once focus has left the chain
  // of popups: focus on a popup it opened or on a popup it belongs to leaves it open, as a menu
  // stays open beside its submenu, and a submenu while its menu is clicked, for the client to
  // close.
  void dismiss(uint32_t popup);

  // Where focus goes when a focused popup goes: the nearest popup or window of those it belongs
  // to that is still open and shown, or zero for none.
  uint32_t successorOf(uint32_t popup);

  // Puts a window in fullscreen in the workspace shown, or takes the one there out, and shows the
  // result whether or not its client draws again.
  void present(uint32_t window, bool fullscreen);

  // Handles Window.setFullscreen: enters fullscreen for a shown window that has focus or owns the
  // focused popup, or leaves it, setting whether the window is fullscreen afterwards. False with
  // `error` set for a window that cannot enter now.
  bool requestFullscreen(uint32_t window, bool enabled, bool &fullscreen,
                         desktop::SystemCallError &error);

  // Lets the program `session` bring one of its windows forward, as Compositor.allowActivation
  // asks for the program `asker`, which must be one a person is using: it has the focus, or had it
  // within Activations::kLifetime. A window of `session`'s that opened without the focus just
  // before comes forward at once. kNotReady for an asker not in use. With `behind`, or for a
  // program used through a borrower, its windows go to the borrower's workspace instead.
  desktop::SystemCallError allowActivation(uint64_t session, uint64_t asker, bool behind, bool tab);

  // Records the programs that launched `session`, nearest first, as its connections give them, so
  // a program the focused one launched counts as in use when it asks for another to come forward,
  // as a second instance passing its opening to the first does.
  void noteLaunchers(uint64_t session, const std::vector<uint64_t> &launchers);

  // Handles Compositor.adopt for the program `application`, whose session is `session`: the dialog
  // or tiled window whose own channel's far end is `peer` is drawn by it from then on, through the
  // channel this returns. See services/windows.md, Dialogs drawn by another program.
  desktop::ChannelHandle adopt(uint64_t peer, std::string application, uint64_t session,
                               desktop::SystemCallError &error);

  // Handles Window.activate for `window`, a window of the program `session`: shows the workspace it
  // is on and it within its stack, raises it if it floats, and gives it focus, once its program was
  // allowed to. kAccessDenied otherwise. See services/windows.md, Activation.
  desktop::SystemCallError activate(uint32_t window, uint64_t session);

  // Window.activate for the panel's toast, which gives it the keyboard.
  desktop::SystemCallError activateToast(uint32_t window);

  // Handles Window.setStatus for `window`: takes what it says it is doing in place of what it said
  // before, and gives the state it is taken as. See services/status.md.
  desktop::window::StatusState setStatus(uint32_t window, desktop::window::Status status);

  // Says which programs given `windows:interrupt` a person lets interrupt, by application, and that
  // the answers may have changed. See services/status.md, Who may interrupt.
  void allowInterrupts(std::function<bool(const std::string &)> allows);
  void interruptsChanged();

  // Handles Window.setRestore for `window`: takes how its program comes back to it, or with no id,
  // that it does not. See services/restore.md.
  desktop::SystemCallError setRestore(uint32_t window, desktop::window::Restore restore,
                                      bool &kept);

  // Handles Window.asleep for `window`: the restore ids of its program's windows that are asleep.
  std::vector<std::string> asleepWith(uint32_t window);

  // The window of `program` asleep under the id `restore`, or zero.
  uint32_t asleepAs(const std::string &program, std::string_view restore);

  // Answers Compositor.asleep once its generation is not `since`.
  void asleep(desktop::rpc::Compositor::AsleepContext context);

  // Handle Compositor.drawAsleep and Compositor.closeAsleep, the last giving false for a window
  // that is not asleep.
  desktop::ChannelHandle drawAsleep(uint32_t window, desktop::SystemCallError &error);
  bool closeAsleep(uint32_t window);

  // Handles Compositor.programCrashed.
  void programCrashed(uint64_t session, uint64_t crash);

  // Whether windows come back after a restart: system.windows' `restore`, asked when they would.
  void restoreWindows(std::function<bool()> wanted) { restoring_ = std::move(wanted); }

  // Answers Compositor.statuses once its generation is not `since`.
  void statuses(desktop::rpc::Compositor::StatusesContext context);

  // Handles Compositor.attend: answers once a person is at the window of the first of `programs`
  // that has one, or of `application`, which says `line` until then. withdraw() drops what `caller`
  // left waiting. See services/status.md.
  void attend(desktop::rpc::Compositor::AttendContext context,
              const std::vector<uint64_t> &programs, const std::string &application,
              std::string line);
  void withdraw(const desktop::base::rpc::Server &caller);

  // Handles Compositor.showStatus: what a person chose to do with `window`'s status `serial`.
  desktop::SystemCallError showStatus(uint32_t window, uint64_t serial, ::StatusAnswer answer,
                                      std::string_view action);

  // Visibility after workspace, tab and fullscreen filtering, including the panel and overlays.
  bool visible(uint32_t window);

  // Whether a window is one a locked session shows: the lock screen, or a toast made for it.
  bool showsLocked(uint32_t window);

  // Handles Window.setSize: a floating window takes the size about its middle at once, and any
  // other window with a frame keeps it for when it floats. Fullscreen keeps its normal placement
  // and returns the display content size. False for the panel and overlays.
  bool resizeFloating(uint32_t window, uint32_t &width, uint32_t &height);

  // Drops windows whose channels have closed. Swept rather than notified, like the terminal's
  // callers; a window's server reports when its loop ends, since a departed client commits no more
  // frames that would otherwise trigger a pass.
  //
  // A finished window's server is destroyed without waiting for it to idle: no Window handler
  // suspends, and the calls a window keeps waiting are its service's own members, destroyed with
  // it.
  void reap();

  // Asks a window to close, as its frame's close button does. The window goes away when the client
  // closes its channel, which reap() sweeps.
  void closeWindow(uint32_t identifier);

  // Asks every window to close and returns how many were asked, after keepForStop. See
  // Compositor.closeAll.
  uint32_t closeAllWindows();

  // Saves the workspaces and what brings programs back to their windows as they are, and the
  // workspaces then no more until another window opens, since this is how a stop begins and the
  // stop may not wait for a later save. Gives true once they are written.
  desktop::base::Async<bool> keepForStop();

  // Sets a window's content cursor by name, as in Window.setCursor. False if the Cursors set lacks
  // the name. Empty means the arrow.
  bool chooseCursor(uint32_t identifier, std::string_view name);
  // Sets it to a client's picture instead, as in Window.setCursorImage. Null hides it.
  bool pictureCursor(uint32_t identifier, std::shared_ptr<const Scene::Picture> picture);
  bool capturePointer(uint32_t identifier, bool enabled);
  bool relativePointerCaptured() const { return seat_.relativeOwner() != 0; }
  bool captureKeyboard(uint32_t identifier, bool enabled);

  Scene &scene() { return out().scene; }

  // The shown workspace's tree and floating layer. Only its windows are on screen, so these are
  // what pointer gestures and most shortcuts act on.
  Layout &layout() { return workspaces_.shown().layout; }
  desktop::compositor::Floating &floating() { return workspaces_.shown().floating; }

  const desktop::compositor::Workspaces &workspaces() const { return workspaces_; }

  // Shows the workspace at a position on its output and focuses what had focus there when it was
  // left. The panel's dialogs come along to the panel's output, since they are modal to the panel.
  // False for a position with no workspace.
  bool showWorkspace(size_t position);

  // Three fingers swiped between the current output's workspaces, as GestureOutput has it. On the
  // GPU they follow the fingers and settle on one as the fingers lift. Otherwise, and between
  // workspaces one of which has a fullscreen window, which hides the panel the others slide
  // beneath, the switch comes at once when the fingers have gone far enough. While the session is
  // locked it does nothing.
  void swipe(desktop::compositor::SwipePhase phase, double travel, double speed);

  // Focuses `window`, which output `key` shows, or with none takes focus from a window on another
  // output.
  void focusOn(uint32_t key, uint32_t window);

  // The output beside output `key` on a side, sharing that edge with it over the most of it, if
  // any.
  std::optional<uint32_t> outputBeside(uint32_t key, desktop::compositor::Side side) const;

  // The window the stack along output `key`'s edge facing `side` shows, level with the middle of
  // `window`'s content, which is on the output on that side of it; or zero.
  uint32_t windowFacing(uint32_t key, desktop::compositor::Side side, uint32_t window);

  // For an arrow key at the edge of an output: focuses what the output beside it on `side` shows
  // across the edge from `window`, or what it would focus, making it current; or moves `window`
  // there, into the stack across the edge, keeping its focus.
  void focusAcross(uint32_t window, desktop::compositor::Side side);
  void moveAcross(uint32_t window, desktop::compositor::Side side);

  // Moves the workspace the current output shows to the output beside it on `side`.
  void workspaceAcross(desktop::compositor::Side side);

  // Places the output display/0 calls `identifier`, in use, with its top left corner at (x, y) in
  // the logical units every output shares, as a person arranges displays: moved the least that has
  // it touch another without overlapping, the others staying, and then all moved together so the
  // least x and y are zero (arrangement::arrange). Every output's place is kept in the record of
  // the set of displays connected. False for an output not in use.
  bool placeOutput(uint32_t identifier, int32_t x, int32_t y);

  // Moves the workspace at `position` to the output display/0 calls `identifier`, keeping its
  // place in the order (Workspaces::move): one shown is shown there, with the focus following it.
  // True for the output it is on, which changes nothing; false for an unknown position or an
  // output not in use.
  bool moveWorkspace(size_t position, uint32_t identifier);

  // Sends the panel's dialogs to the workspace its output shows, keeping what that focuses, since
  // they are modal to the panel.
  void gatherPanelDialogs();

  // Where a swipe has a workspace go on from: how much of the way to it is behind it, below zero
  // if it was going the other way, and how long the rest takes, in microseconds.
  struct Swiped {
    float covered = 0;
    uint64_t duration = 0;
  };
  bool showWorkspace(size_t position, std::optional<Swiped> swiped);

  // The position of the workspace after or before the one shown among the current output's.
  std::optional<size_t> workspaceBeside(bool forward) const;

  // The part of an output its workspaces are shown in, below its panel, in its pixels.
  Rectangle workspaceAreaOn(uint32_t key);

  // An image of `area` of an output composing on the GPU, as `paint` paints it, or null.
  sk_sp<SkImage> captureWorkspace(Output &output, const Rectangle &area,
                                  const std::function<void(SkCanvas &)> &paint);

  // A picture of a workspace not shown, of its windows' last buffers, for a swipe to bring in.
  sk_sp<SkImage> pictureOf(uint32_t key, desktop::compositor::Workspace &workspace);

  // Moves a window being dragged to another workspace, with the window it is a dialog of and every
  // dialog of that, leaving focus and the arrangement to the caller. Nothing for the workspace it
  // is in.
  void carryTo(uint32_t window, desktop::compositor::Workspace &to);

  // Moves a window to the workspace at a position, with the window it is a dialog of and every
  // dialog of that, and shows that workspace if `follow`. False for the panel's dialogs, a window
  // in no workspace, or one already there.
  bool sendWindow(uint32_t window, size_t position, bool follow);

  // Makes a workspace after the last, without showing it, and returns its position: count() when
  // the name is too long or there are already as many as there may be.
  size_t createWorkspace(std::string_view name);
  bool renameWorkspace(size_t position, std::string_view name);

  // Deletes a workspace, giving its windows to the one before it. False for the only one.
  bool deleteWorkspace(size_t position);

  // Forgets where applications go back to in a workspace. False for a position with no workspace.
  bool resetWorkspace(size_t position);

  // Answers `context` with the workspaces once their generation differs from the one asked about.
  void workspaces(desktop::rpc::Compositor::WorkspacesContext context);

  // Answers `context` with the outputs once their generation differs from the one asked about, and
  // notices a change to what Compositor.outputs reports, answering those waiting.
  void outputs(desktop::rpc::Compositor::OutputsContext context);
  void noticeOutputs();

  // A pointer being read, as Compositor.pointers lists it, from addPointer until removePointer is
  // given the key it returned; and answers `context` with them once their generation differs from
  // the one asked about.
  struct PointerUse {
    std::string identity;
    std::string name;
    ::PointerKind kind = ::PointerKind::MOUSE;
    bool wheel = false;
  };
  uint64_t addPointer(PointerUse use);
  void removePointer(uint64_t key);
  void pointers(desktop::rpc::Compositor::PointersContext context);

  // Whether copies join the history: off, every one but the one the clipboard holds and the pinned
  // are forgotten, and no more are kept. See services/windows.md, Clipboard history.
  void keepClipboardHistory(bool kept) {
    history_.setEnabled(kept);
    answerClipboardHistory();
  }

  // The clipboard's history (Compositor.clipboardHistory and the calls after it).
  void clipboardHistory(desktop::rpc::Compositor::ClipboardHistoryContext context);
  desktop::base::Async<desktop::SystemCallError> useClipboardEntry(uint64_t entry, bool paste);
  desktop::base::Async<desktop::SystemCallError> pinClipboardEntry(uint64_t entry, bool pinned);
  desktop::base::Async<desktop::SystemCallError> removeClipboardEntry(uint64_t entry);
  void clearClipboardHistory();

  // Sends `text` to the current window once it has the focus again (Compositor.insertText).
  desktop::SystemCallError insertText(std::string_view text);

  // Answers `context` with the current window once its generation differs from the one asked about.
  // See Compositor.current.
  void current(desktop::rpc::Compositor::CurrentContext context);

  // Asks the current window for its menu, placed below the panel at `left`, `width` in the panel's
  // logical units. False without a panel or a current window. See Compositor.currentMenu.
  bool currentMenu(int32_t left, uint32_t width);

  // Answers with the compositor's own keys. See Compositor.desktopKeys.
  void desktopKeys(::Compositor::DesktopKeysResults::Builder results) const;

  // Answers with the current window's commands. See Compositor.currentCommands.
  void currentCommands(::Compositor::CurrentCommandsResults::Builder results);

  // Sends `window`, if it is current, `command` for its command `id`, kSuccess, or says why not.
  // See Compositor.runCommand.
  desktop::SystemCallError runCommand(uint32_t window, std::string_view id);

  // Answers `context` with the windows once their generation differs from the one asked about. See
  // Compositor.windows.
  void listWindows(desktop::rpc::Compositor::WindowsContext context);

  // A channel to `window`'s controls, handing the window the other end, or an invalid handle and
  // why not. See Compositor.automate.
  desktop::ChannelHandle automate(uint32_t window, desktop::SystemCallError &error);

  // Highlights a rectangle of `window`'s content in its logical units for `caller`, or takes the
  // highlight away for an empty one; false for a window not listed. See Compositor.highlight.
  bool highlight(uint32_t window, Rectangle area, const desktop::base::rpc::Server &caller);

  // Compositor.lendWorkspace, useWindow, setAside, showWindow and closeWindow, for the program
  // `session` on the connection `caller`. See services/windows.md, Windows used off screen.
  desktop::SystemCallError lendWorkspace(std::string_view name, uint64_t session,
                                         const desktop::base::rpc::Server &caller);
  desktop::SystemCallError useWindow(uint32_t window, const desktop::base::rpc::Server &caller);
  desktop::SystemCallError setAside(uint32_t window, bool aside,
                                    const desktop::base::rpc::Server &caller);
  desktop::SystemCallError showWindow(uint32_t window, uint64_t session);
  desktop::SystemCallError askToClose(uint32_t window);

  // Takes back what a connection given `windows:automate` had of the screen, as it ends: its
  // highlight and its workspace.
  void endAutomation(const desktop::base::rpc::Server &caller);

  // Answers `context` with the picture it asks for, held in memory charged to `payer`, or fails it:
  // at once, or for a selection once a person has drawn it or will not. See Compositor.screenshot
  // and services/windows.md, Screenshots.
  void screenshot(desktop::rpc::Compositor::ScreenshotContext context, Payer payer);

  Rectangle hold(uint32_t key, int32_t x, int32_t y, uint32_t width, uint32_t height) const;

  // Clamps an overlay's requested logical rectangle to the screen, records it and re-lays out.
  // False for a window that is not an overlay, which makes setGeometry return kNoCall for other
  // kinds.
  bool reposition(uint32_t identifier, int32_t &x, int32_t &y, uint32_t &width, uint32_t &height);

  // How far a modeless dialog stands off from its parent's side, in logical units.
  static constexpr uint32_t kBesideGap = 8;

  // A dialog's frame size before its client sets one, in logical units.
  static constexpr uint32_t kDialogStartWidth = 320;
  static constexpr uint32_t kDialogStartHeight = 200;

  // The maximum number of overlays per screen, and an overlay's size before its client sets one.
  static constexpr size_t kMaximumOverlays = 16;
  static constexpr uint32_t kOverlayStartExtent = 1;

  // Marks every window's frame as changed, whether or not the layout changed.
  void redecorate();

  // Handles a new size of the first output: windows are laid out again and notified.
  bool resize(uint32_t width, uint32_t height, uint32_t stride);

  // Handles a new system scale, which works like a new mode: the outputs that follow it change
  // logical size, the space every output shares counts its pixels at it, and every window is laid
  // out again and told its scale.
  bool rescale(uint32_t scale);

  // Where a display's own scale, mode, variable refresh, color and HDR come from,
  // system.display.displays, by its identity. See displayScale, lightingFor, colorFor and hdrFor.
  void chooseDisplays(
      std::function<std::optional<uint32_t>(const std::string &)> scale,
      std::function<std::optional<desktop::compositor::ChosenMode>(const std::string &)> mode,
      std::function<bool(const std::string &)> variableRefresh,
      std::function<std::string(const std::string &)> color,
      std::function<desktop::compositor::ChosenHdr(const std::string &)> hdr) {
    chosenScale_ = std::move(scale);
    chosenMode_ = std::move(mode);
    chosenVariableRefresh_ = std::move(variableRefresh);
    chosenColor_ = std::move(color);
    chosenHdr_ = std::move(hdr);
  }
  // Once they change: each output's scale, color and HDR range decided again, and each lit output
  // lit again at the mode chosen for its display, in HDR or not, if it is not at it.
  void redisplay();

  // Handles a saved change to system.appearance: frames and the desktop are redrawn in its colors,
  // with the caption font and wallpaper it names. A caption family that will not open keeps the
  // current one.
  bool restyle(const desktop::ui::Appearance &appearance);

  // Computes every window's position, notifies those that changed, and marks what moved. A focused
  // window no longer shown passes focus to `successor`; see Seat::place.
  //
  // kEase is for a change to which tiles a workspace holds or where they are, such as an opening,
  // closing or moved window: with effects, tiles that stay on screen move to their new frames over
  // a moment rather than at once (see Scene::place). Anything that follows the pointer, a
  // fullscreen switch and a new output or scale snap.
  enum class Motion { kSnap, kEase };
  void arrange(uint32_t successor = 0, Motion motion = Motion::kSnap);

  // Carries out a window management shortcut, with the argument it was bound with.
  void command(desktop::compositor::Command command, uint32_t argument = 0);

  // The panels, at most one an output, each shown on the output it was made for: whether a window
  // is one, the one on output `key`, if any, and whether there is any.
  bool isPanel(uint32_t window) const;
  uint32_t panelOn(uint32_t key) const;
  bool anyPanel() const;

  // Posts one of the panel's own events on the input queue of the current output's panel, or of
  // any panel when that output has none.
  void tellPanel(desktop::compositor::Input kind) {
    auto panel = panelOn(workspaces_.current());
    for (const auto &entry : windows_) {
      if (!panel && entry.panelOutput) {
        panel = entry.service->identifier();
      }
    }
    if (auto *window = windowFor(panel)) {
      desktop::compositor::Event event;
      event.kind = kind;
      window->post(event);
    }
  }

  // A rectangle in the logical units of output `key`'s area below its panel, in that output's
  // pixels, as its scene draws.
  Rectangle onScreen(uint32_t key, const Rectangle &area) const;

  // Shows a drop hint in output `key`'s scene, in its pixels, and takes away any other output's.
  // An empty one takes every output's away.
  void hint(uint32_t key, const Rectangle &area, uint64_t now);

  // Where a window would float with its caption centered on a point of the area below the panel,
  // in logical units, at its preferred size or half the area's: floatAround for a window the
  // workspaces hold, or none, and floatingAt for one `width` by `height`.
  Rectangle floatAround(uint32_t window, int32_t x, int32_t y);
  static Rectangle floatingAt(uint32_t width, uint32_t height, int32_t x, int32_t y);

  // Where a window dragged to a point of output `key`, in logical units, would be sent: its
  // panel's target for another workspace under the point, with `shown` set to it in output pixels.
  // Null while that output has no panel or its panel is hidden, and for a window that is not sent,
  // as a panel's dialogs are not.
  const desktop::compositor::WorkspaceTarget *targetAt(uint32_t key, uint32_t window, int32_t x,
                                                       int32_t y, Rectangle &shown);

  // Follows a drag of `window` over the target of `workspace`, or zero for none, and wakes when it
  // has been held there long enough to show that workspace; see Spring.
  void holdOver(uint32_t window, uint32_t workspace);
  desktop::base::Task watchSpring();

  // Shows the guide to the keys once a Super key has been held alone for kGuideDelay, and hides it
  // when that ends, by telling the panel. Called after every key the shortcuts see. See
  // services/windows.md, The guide to the keys.
  void followGuide();
  desktop::base::Task watchGuide();

  // Takes a window still being dragged to a workspace and shows it there, the drag going on. A
  // window fullscreen there leaves fullscreen, as focusing another window makes it, so the one
  // carried is seen. Does nothing once the drag has ended.
  void springInto(uint32_t window, uint32_t workspace);

  // Takes a window out of the tree into the floating layer at `area`, or back, joining the stack
  // under its middle. Either way it is shown, raised and focused.
  void toFloating(uint32_t window, const Rectangle &area);
  void toTiled(uint32_t window, const desktop::compositor::Drop &drop);

  // The coordinate system of the device whose reports follow, set before each batch of them; see
  // Seat::axes.
  void axes(bool absolute, uint32_t width, uint32_t height, Rectangle onto = {}) {
    seat_.axes(absolute, width, height, onto);
  }

  // Where a touchscreen's touches land, in the pixels the outputs share: the built-in display, the
  // panel a laptop's touchscreen covers, or on a machine without one, the primary output. Empty
  // while that display is not in use, as with the lid closed.
  Rectangle touchArea() const;

  // One report from each device. Only this program moves the cursor: a driver reports what its
  // device said, and the compositor computes where that puts the pointer.
  //
  // A touchpad's scrolling is in a phase of its gesture (seat.h's Seat::pointer); a wheel's is not.
  // A touchscreen's reports move the pointer and leave the cursor where it is.
  void
  pointer(uint8_t motion, int32_t x, int32_t y, uint16_t button, uint8_t action,
          int32_t scrollVertical, int32_t scrollHorizontal,
          desktop::compositor::ScrollPhase scrollPhase = desktop::compositor::ScrollPhase::kWheel,
          desktop::compositor::PointerSource source = desktop::compositor::PointerSource::kMouse);
  void key(uint16_t code, uint8_t action);

  // A key pressed or repeated with Super that the compositor has no use for, to the window with the
  // focus, as its own chord. Only keys that type make one.
  void giveChord(uint16_t code, uint8_t action, std::string_view text);

  // When the device input being handled reached the machine, or zero between reports: what the
  // events it delivers to windows carry. See window.capnp's InputEvent.
  void arrived(uint64_t time) { inputTime_ = time; }

  // Called with true for each press or repeat of a brightness-up key, and false for brightness
  // down, which windows do not receive.
  void onBrightnessKey(std::function<void(bool up)> pressed) {
    brightnessKey_ = std::move(pressed);
  }

  // Like brightness, the volume and mute keys are system controls and are kept from windows.
  void onSoundKey(std::function<void(SoundKey)> pressed) { soundKey_ = std::move(pressed); }

  // The seat's Caps Lock, which every keyboard's light shows, and who hears it turn over.
  bool capsLock() const { return keymap_.capsLock(); }
  void onCapsLock(std::function<void(bool on)> changed) { capsLocked_ = std::move(changed); }

  // Requests a composition pass. One pass runs at a time and repeats for anything that arrived
  // meanwhile, so calling this during a pass does nothing extra. On the GPU a pass that would draw
  // waits until no present is queued and then until the Pacing says, so that one pass a refresh
  // draws everything damaged during it.
  void wake();

  // The first output's Output.showing changed: what the screen shows, and whether the framebuffer
  // was last flushed through the compositor's connection. Redraws everything when the screen is not
  // the compositor's picture.
  void showing(bool framebuffer, bool flushedHere);

  // A batch of input arrived: wakes an idle-blanked screen if the lid is open and restarts its
  // countdown. Called before the batch's events, which the Idle policy may then keep from windows.
  void touched();

  // Handles Compositor.light: lights a blank screen and restarts its countdown as input does, but
  // leaves the next input to windows.
  void light();

  // A firmware lid reading. Closing keeps the display blank until the lid reopens.
  void lid(bool open);

  // A new idle timeout in microseconds, counted from the last input, and the one while the session
  // is locked. Zero never blanks, or leaves a locked session to the first.
  void blankAfter(uint64_t timeout, uint64_t locked);

  // How long since the last input, in microseconds. See Compositor.idle.
  uint64_t idleFor() const {
    auto now = monotonicNow();
    return now > idle_.last() ? now - idle_.last() : 0;
  }

  // Asks the first output's display what brightness it has, which says whether it has a
  // backlight, then sends it the brightness chosen. Until it answers, Compositor.brightness waits.
  // Called after serve(), and again whenever the first output shows another display, which may
  // have a backlight where the last had none.
  void probeBacklight();

  // Sets the brightness, a percentage, clamped to 0 to 100: eases the display to it and answers
  // the callers following it at once. Only the latest level is sent while one is being answered.
  // After a display refuses, brightness is left alone. See Compositor.brightness.
  void brighten(double percent);

  // Whether the machine runs on its battery, on which HDR raises the panel's backlight less.
  void powered(bool onBattery);

  // The night light's settings, and the system's time zone, which places its sunset. Either has
  // the night light work out again whether it is on (followNight). See services/color.md,
  // Night light.
  void nightLight(const NightSettings &settings);
  void timeZone(std::string zone);

  // The machine woke, or may have: the night light works out again whether it is on, since its
  // timer counted none of the time asleep.
  void woke();

  // The brightness, or none when the display has no backlight or has not yet said whether it has.
  std::optional<double> brightness() const {
    return (backlight_ == Backlight::kPresent) ? brightnessPercent_ : std::nullopt;
  }

  // Answers `context` with the brightness once its generation differs from the one asked about.
  void brightness(desktop::rpc::Compositor::BrightnessContext context);

  // Called whenever brightness() changes: the level, or the display saying whether it has a
  // backlight.
  void onBrightened(std::function<void()> brightened) { brightened_ = std::move(brightened); }

  // Fails Compositor.setBrightness as Compositor.brightness would, or returns false to go ahead.
  bool refuseBrightness(desktop::rpc::Compositor::SetBrightnessContext &context);

  // The window with this identifier, or null if it is gone. Looked up rather than held across
  // waits, since a client can close its channel at any time and reaping invalidates pointers.
  WindowService *windowFor(uint32_t identifier);

  desktop::base::Executor &executor() { return executor_; }

  // One recorded composition pass. See Compositor.passes.
  struct Pass {
    uint64_t sequence = 0;
    // When it began, on the monotonic clock in microseconds.
    uint64_t began = 0;
    uint32_t composite = 0; // Microseconds.
    uint32_t present = 0;   // Microseconds.
    uint32_t rectangles = 0;
    uint64_t pixels = 0;
    uint32_t gpu = 0; // Microseconds.
    // Composed nothing, and showed a window's buffer as it is.
    bool scannedOut = false;
    // How long before its refresh the pass was aimed to start, and whether it missed that refresh.
    uint32_t margin = 0; // Microseconds.
    bool missed = false;
  };

  // The recorded passes of the output with this identifier after `since`, oldest first, or of the
  // primary output for kPrimaryOutput. Nothing for an output the compositor has not composed onto.
  static constexpr uint32_t kPrimaryOutput = UINT32_MAX;
  std::optional<std::vector<Pass>> passesSince(uint32_t identifier, uint64_t since);

  // Damages the whole screen, and answers `context` once a pass has presented it.
  void redraw(desktop::rpc::Compositor::RedrawContext context);

  // What the compositor holds in GPU memory, for Compositor.memory: the device's, and each output
  // composing on the GPU's, by its identifier. Nothing when none does.
  struct GpuMemory {
    std::optional<desktop::compositor::GpuDevice::Memory> device;
    std::vector<std::pair<uint32_t, desktop::drawing::VulkanDisplay::Memory>> outputs;
  };
  GpuMemory gpuMemory() const;

  // Drops the redraws and brightness waits a caller asked for, before its server is destroyed.
  void forget(const desktop::base::rpc::Server &caller);

  // An item an application put on the bar (Compositor.addBarItem), held until the desktop takes it
  // with Compositor.nextBarItem. False while kMostOfferedItems wait.
  // `interrupts` says whether the program was given `windows:interrupt`.
  bool offerBarItem(std::string application, uint64_t session, bool interrupts,
                    desktop::base::Channel item);
  void nextBarItem(desktop::rpc::Compositor::NextBarItemContext context);
  void answerBarItem();

  // What the program `program` plays, over the connection `from` (Compositor.setPlayback), and the
  // calls waiting for a media key meant for it (Compositor.mediaKey). See services/windows.md,
  // Media keys.
  void setPlayback(const desktop::base::rpc::Server *from, uint64_t program,
                   desktop::compositor::MediaPlayers::Playback playback);
  void mediaKey(desktop::rpc::Compositor::MediaKeyContext context);

  // Gives a media key to the player it is meant for, if there is one.
  void pressMediaKey(::MediaKey key);
  // Gives every player that plays its play/pause key (Compositor.pausePlayback).
  void pausePlayback();

  // A remote control's button (Compositor.pressRemote).
  void pressRemote(::RemoteButton button);

  // Whether anything plays (Compositor.playing), and the calls waiting for that to change.
  void playing(desktop::rpc::Compositor::PlayingContext context);

  // Reads the workspaces kept under /User once it is there, and keeps them there from then on.
  // Called once, when windows can be served.
  void keepWorkspaces();

  // Keeps the pinned copies of the clipboard's history under /User, restoring those kept before
  // once it is there. See services/windows.md, Clipboard history.
  void keepPinnedCopies();

  // Reads the installed programs' launcher entries, and follows bundles arriving and leaving, so a
  // window's frame shows its program's own icon. Called once, when windows can be served.
  void followApplications();

private:
  // How many passes are kept for Compositor.passes.
  static constexpr size_t kPassesKept = 1024;

  // Gives an output's scene the appearance's wallpaper composed for it, or none. Reading, decoding
  // and scaling the picture are the pictures_ worker's, and the scene shows what it had until they
  // are done, but before the first output is served: there is no frame to hold up, and the first
  // one is to continue the boot splash.
  void rewallpaper(Output &output);
  desktop::base::Task composeWallpaper(Output &output);

  // Requests a pass of one output, as wake() does of each.
  void wake(Output &output);

  // Composites one output and presents the result, carrying the commits of the windows in its
  // scene. On the CPU it answers them once flushed. On the GPU, once the pass is queued, if nothing
  // reads the buffers they replaced (composed()), and otherwise once shown() says the present
  // reached the screen.
  desktop::base::Task present(Output &output);

  // One output's new mode, which lays every window out again.
  bool resize(Output &output, uint32_t width, uint32_t height, uint32_t stride);

  // An output's framebuffer, mapped once. False, with the reason logged, if it cannot be.
  bool map(Output &output, desktop::PagesetHandle pages);

  // What one output shows changed; see showing().
  void showing(Output &output, bool framebuffer, bool flushedHere);

  // The caption text at the current scale and appearance, made again for a new scale or caption
  // font, and every output's Scene attached again with it, since a Scene borrows it.
  void retitle();

  // Places the active outputs side by side in one space of pixels, the first at the origin and
  // each other to the right of the last, top edges level, and has the seat keep the cursor within
  // them. Called whenever an output is lit, goes dark or changes size.
  void arrangeOutputs();

  // Arranges again once an output has been dark for kDarkHold, when its workspaces go to the first.
  desktop::base::Task holdDark(Output &output);

  // An output's new mode, or zero by zero when it has gone dark, whose workspaces then go to the
  // primary output after kDarkHold. False when it is lit at a mode it cannot be composed at.
  bool modeChanged(Output &output, uint32_t width, uint32_t height, uint32_t stride);

  // Shows the cursor on the output it is over, where a mouse put it, and nowhere else; and gives
  // an output's Scene the cursor's picture.
  void placeCursor();
  void showCursorPicture(Output &output);

  // followOutputs' task; opening an output besides the first once it is lit, and following its
  // mode and what it shows, until its driver ends.
  desktop::base::Task follow(desktop::rpc::Display::Client &engine);
  desktop::base::Async<bool> open(Output &output, desktop::rpc::Display::Client &engine);
  desktop::base::Task watchMode(Output &output);
  desktop::base::Task watchShowing(Output &output);

  // Keeps a pass in the record Compositor.passes reads.
  void record(Output &output, const Pass &pass);

  // Answers the commits and redraws carried by an output's passes up to `pass`, which reached the
  // display at `presented`, or zero if they did not.
  void answer(Output &output, uint64_t pass, uint64_t presented);

  // Answers the commits carried by an output's passes up to `pass`, a pass on the GPU just queued,
  // before it reaches the screen; redraws wait for that.
  void composed(Output &output, uint64_t pass);

  // An output's GPU presents up to `present` are on its screen: records their passes and answers
  // what they carried.
  void shown(Output &output, uint64_t present);

  // Awaits an output's GPU backend's presents reaching the screen, for as long as it presents.
  desktop::base::Task watchPresents(Output &output);

  // Waits until `start` on the monotonic clock and then runs a pass of an output's, however the
  // Pacing would place one by then.
  desktop::base::Task paceTo(Output &output, uint64_t start);

  // Starts the idle countdown if one is due and none is running, or moves a running one to the
  // current deadline.
  void countDown(bool moved);

  // Waits for the idle deadline, which input can move meanwhile, dims the backlight shortly before
  // it and blanks the display once it has passed.
  desktop::base::Task watchIdle();

  // Dims or brightens the backlight as the Idle policy says. One dimmed stays so as the screen goes
  // dark, and brightens once it is lit again.
  void followDim();

  // Stops drawing and blanks once the queued presents are shown.
  void darken();

  // Sends the Idle policy's desired blank state, one request at a time, following any change
  // during the reply. After a display refuses, blanking is off.
  desktop::base::Task setBlank();

  // Asks the display for its brightness, then sends the brightness waiting to be sent until none
  // is.
  desktop::base::Task sendBrightness();
  // Moves the backlight to the brightness set, less what dimming takes, over `duration`
  // microseconds, or at once where no one would see it move.
  void aimBacklight(uint64_t duration);
  desktop::base::Task moveBacklight();
  // Has where the backlight is on its way there, with what the panel's headroom adds, sent.
  void sendBacklight();

  // Answers the brightness waits that are behind, or fails them all once there is no backlight.
  void answerBrightness();

  // Whether an output's passes compose on the GPU.
  static bool onGpu(const Output &output) { return output.gpu && output.gpu->presenting(); }

  // Whether any output's do, which window buffers are then made for.
  bool anyOnGpu() const;

  // An output composes on the CPU, redrawing everything, and tries the GPU again as its recovery
  // says. `why` is logged.
  void fallBack(Output &output, const std::string &why);

  // Every output composes on the CPU, as for a window buffer the GPU could not share.
  void fallBackAll(const std::string &why);

  // Why an output stops composing on the GPU.
  enum class Leaving {
    // Its backend failed. The GPU is tried again later, as its recovery says.
    kFailed,
    // Its display went dark. It composes on the GPU again once lit.
    kDark,
    // It opens another swapchain at once, at another size or in another color space, on the
    // device it presented with, which worked.
    kReopening,
  };

  // The part of fallBack that leaves the output's screen as it is: its GPU backend stops
  // presenting, its windows are shown with their raster images, and what its queued presents
  // carried is answered.
  void stopGpu(Output &output, const std::string &why, Leaving leaving = Leaving::kFailed);

  // Opens a backend for an output at `width` by `height` on the GPU the outputs share, and
  // composes on it from the next pass. The device is opened again if no output presents on it,
  // unless the last to leave it was reopening. The caller shows the output's windows again and
  // attaches its scene again. False, with `why`, if there is none.
  bool openGpu(Output &output, uint32_t width, uint32_t height, std::string &why);

  // The display draws an output's cursor where it can, so a pointer moving costs no pass.
  void startCursorPlane(Output &output);

  // Gives back GPU memory nothing uses, as Chromium's GPU process does; see services/windows.md,
  // GPU memory. gpuWorked follows each pass on the GPU: at most once a second it frees what
  // nothing has used for kGpuUnused, and it starts trimGpuWhenIdle, which frees everything nothing
  // uses kGpuIdle after the last pass, and again kGpuIdle after that, since Graphite counts what
  // it learns was let go as used when it learns it. trimGpuUnderPressure frees everything nothing
  // uses when memory comes under pressure, and at the critical level atlases and uploads too.
  static constexpr uint64_t kGpuUnused = 5'000'000; // Microseconds.
  static constexpr uint64_t kGpuIdle = 1'000'000;
  void gpuWorked();
  void trimGpu(std::chrono::milliseconds unused);
  void freeUnusedGpu();
  uint64_t gpuKept() const;
  desktop::base::Task trimGpuWhenIdle();
  desktop::base::Task trimGpuUnderPressure();

  // After an output left the GPU, tries it again when its recovery says, until it comes back or
  // recovery gives up, then redraws everything on it.
  desktop::base::Task returnToGpu(Output &output);

  // Whether an output composing on the CPU composes on the GPU when next attached: the outputs
  // compose there, its display is neither dark nor being lit another way (light), and it is
  // neither waiting to try again after leaving the GPU nor given up on it.
  bool joinsGpu(const Output &output) const;

  // A lit output whose display was dark when it was last attached composes on the GPU now, where
  // it would have then, attached again for it. True if it was.
  bool rejoinGpu(Output &output);

  // Copies the pages of every mirrored buffer of an output's that changed into its mirror. Only
  // once the GPU has finished with the mirrors, which it has when no present is queued, as before a
  // pass draws.
  void refreshMirrors(Output &output);

  // The output whose scene `scene` is, or null.
  Output *outputWith(const Scene &scene);

  // Delivers each event to the window the seat addressed. Events for a departed window are dropped.
  void deliver(std::vector<Delivery> &deliveries);

  // Whether a key or button event for the trusted window or the lock screen, `window`, reaches it;
  // see TrustedInput. Every other event does.
  bool passTrusted(uint32_t window, const desktop::compositor::Event &event);

  // The cursor changed: its image if `image`, or where it is. Tells the display where it draws the
  // cursor, and wakes a pass where the Scene does.
  void cursorChanged(bool image);

  // Sends what an output's display has yet to be told about the cursor, one call at a time, until
  // it is told everything. A failure means it draws no cursor, and the Scene goes back to drawing
  // it.
  desktop::base::Task sendCursor(Output &output);

  // Stops using an output's display's cursor, and hides it there.
  void stopCursorPlane(Output &output);
  desktop::base::Task hideCursorPlane(Output &output);

  // Chooses the cursor the pointer shows and updates the scene when it changes. Frames choose their
  // own chrome cursor and the client under the pointer chooses its content cursor. While a finger
  // has the pointer, the cursor shows what is under it rather than what the finger is on. Called
  // after anything that can change either: a pointer report, a layout, or a window choosing a
  // cursor or going away.
  void recursor();

  struct Entry {
    std::unique_ptr<WindowService> service;

    // Null for a window asleep that nothing draws.
    std::unique_ptr<desktop::rpc::Window::Server> server;

    // The window served on other channels, from Window.connect, which go with it.
    std::vector<std::unique_ptr<desktop::rpc::Window::Server>> connections;

    // Surfaces embedded in it (Window.embed), each served on a channel of its own, which go with
    // it, or when their channels close.
    struct Embedded {
      std::unique_ptr<WindowService> service;
      std::unique_ptr<desktop::rpc::Window::Server> server;
    };
    std::vector<Embedded> embedded;

    // Whether its program was opened as itself, which is when anything is kept for it, and how it
    // comes back to the window, with no id for one that has not said (Window.setRestore). See
    // services/restore.md.
    bool kept = false;
    desktop::window::Restore restore;

    // Its program said that it is not to come back.
    bool passing = false;

    // When its program last came back to it, or zero.
    uint64_t wokenAt = 0;

    // Set while it has no program, and is shown in its place until one comes back to it. `restore`
    // is then only the id Open.restore takes, one of the compositor's own unless it is `recorded`.
    struct Asleep {
      ::SleepReason why = ::SleepReason::RESTARTED;
      uint64_t crash = 0;
      bool recorded = false;
      bool waits = false;

      // A person closed it, and reap() sweeps it.
      bool closed = false;

      // The output whose scene has its blank content, once one does.
      std::optional<uint32_t> blankOn;
    };
    std::optional<Asleep> asleep;

    // Whether reap() is to sweep it.
    bool gone() const { return asleep ? asleep->closed : server->finished(); }

    // The title its caption shows; see captionTitle().
    std::string caption;

    // The cursor this window's content requested, by name. Empty means the arrow.
    std::string cursor;

    // Or the picture it supplied instead, when engaged; a null picture hides the cursor.
    std::optional<std::shared_ptr<const Scene::Picture>> picture;

    // While it is hidden, the earliest a pass may carry its next commit.
    uint64_t hiddenDue = 0;

    // The frame size it floats at, in logical units, or zero for half the screen's.
    uint32_t preferredWidth = 0;
    uint32_t preferredHeight = 0;

    // Opened floating where one of its application's windows was, so the first size its client
    // asks for is kept for later rather than undoing that.
    bool returned = false;

    // The object ID of the compositor's end of the window's own channel, the one createWindow,
    // Window.dialog or Window.popup gave, which Compositor.adopt finds the window by.
    uint64_t channel = 0;

    // The program drawing a window another program made, as the Loader names it, and its session,
    // once it has taken the window over (Compositor.adopt); empty and zero while the program that
    // made it draws it. Windows opened through it inherit them. See drawerOf().
    std::string drawer;
    uint64_t drawerSession = 0;

    // The programs that launched the one that made it, nearest first, and whether that program
    // holds `windows:desktop`, which decide whether its windows take the focus as they open
    // (Activations::takesFocus). Dialogs and popups have their opener's.
    std::vector<uint64_t> launchers;
    bool desktop = false;

    // It opened without the focus, as a tab its stack does not show, and its tab says so until it
    // is shown or focused. See services/windows.md, Input.
    bool attention = false;

    // The window this is a dialog of, or zero, and whether the dialog is modeless: neither modal
    // to it nor ever focused, and placed beside it by each size its client asks for until a person
    // moves or resizes it.
    uint32_t parent = 0;
    bool modeless = false;
    bool beside = false;

    // A person has resized it by its frame since it opened, which its configuration reports.
    bool resized = false;
    // Popup ownership is distinct from dialog modality; withdrawn popups have no scene/seat area.
    // `popupRoot` is the window a chain of popups belongs to, which is not itself a popup.
    uint32_t popupOwner = 0;
    uint32_t popupRoot = 0;
    // Its content in the shared pixel space, as the seat has it, and in its output's own pixels, as
    // its scene draws it.
    Rectangle content, popupOwnerContent;
    Rectangle ownContent;
    // Its frame in its output's own pixels and the surface its scene draws it as, which one not
    // shown would have.
    desktop::compositor::Bounds ownFrame;
    Scene::Surface surface = Scene::Surface::kFlat;
    uint32_t popupScale = 0;
    // For a panel, the output it shows on, by the identifier Compositor.outputs gives it, and where
    // it shows each workspace, as it last said (Window.setWorkspaceTargets).
    std::optional<uint32_t> panelOutput;
    std::vector<desktop::compositor::WorkspaceTarget> targets;
    bool withdrawn = false;
    bool tooltip = false; // Drawn in the scene, excluded from the seat and keyboard focus.
    // The icon of the drag under way, which follows the pointer, passive as a tooltip is.
    bool dragIcon = false;
    // A popup its client hid (Window.setPopupShown), out of the scene and the seat but still open,
    // and the place it asked for last, which showing it again uses.
    bool hidden = false;
    PopupRequest popupRequest;

    // The Loader's name for the program it belongs to, and that program's own icon, from its
    // launcher entries, or null for the generic one; and the program's session, as the Loader names
    // it to its services.
    std::string application;
    uint64_t session = 0;
    std::shared_ptr<const desktop::drawing::Icon> icon;

    // Whether its program was given `windows:interrupt`.
    bool interrupts = false;

    // A HUD surface of the panel (Window.hud), how it is placed, and for an interactive one the
    // window that had focus when it opened, which gets it back when it closes.
    bool hud = false;
    Hud hudRequest;
    uint32_t returnFocus = 0;

    // The trusted window (WindowRole.trusted), the content size it asks for, in logical units, and
    // which of its keys and buttons reach it. It gives focus back as an interactive HUD surface
    // does. See services/windows.md, The trusted path.
    bool trusted = false;

    // The lock screen (WindowRole.lock), which is placed and given input as the trusted window is,
    // and so is `trusted` too, but is shown only while the session is locked.
    bool lock = false;
    uint32_t trustedWidth = kDialogStartWidth;
    uint32_t trustedHeight = kDialogStartHeight;
    desktop::compositor::TrustedInput trustedInput;

    // The output current when it opened, which a window outside the workspaces with no owner, such
    // as a HUD surface or the trusted window, stays on; and the output whose scene the window is
    // in. See outputOf().
    uint32_t output = 0;
    uint32_t placedOn = 0;

    // A window's menu (Window.menu): a popup of its owner's, and the content size it asks for, in
    // logical units.
    bool menu = false;
    uint32_t menuWidth = 0;
    uint32_t menuHeight = 0;

    // What this window's menu hangs from, in the pixels every output shares: the caption icon's
    // left edge and the caption's height, or the content's top left corner with no height. Set by
    // every arrangement.
    Rectangle menuAnchor;

    // Where the menu the panel asked for hangs instead, in those pixels: on an owner, until it
    // opens its menu or a press or Super+M asks for it; then on the menu, for as long as it is
    // open. Empty for none. See Compositor.currentMenu.
    Rectangle barAnchor;
  };

  // The program whose clipboard use, drags and drops a window's are: the one drawing it, which
  // for a dialog taken over (Compositor.adopt) is the one that took it.
  static const std::string &drawerOf(const Entry &entry) {
    return entry.drawerSession ? entry.drawer : entry.application;
  }
  static uint64_t drawerSessionOf(const Entry &entry) {
    return entry.drawerSession ? entry.drawerSession : entry.session;
  }

  // What a menu hangs from: the panel's control that asked for it, or its owner's caption icon.
  static const Rectangle &anchorOf(const Entry &menu, const Entry &owner) {
    return menu.barAnchor.empty() ? owner.menuAnchor : menu.barAnchor;
  }

  // Whether a pass of `output` carries a window's commits: always for one on screen, and at most
  // once each kHiddenInterval for one hidden, as a tab behind another or in a workspace not shown,
  // or on an output that is dark, with a wakeup armed for one held back.
  bool carries(Entry &entry, const Output &output, uint64_t now);
  desktop::base::Task wakeHidden(uint64_t due);

  // Puts each commit whose time has come in the scene, which is half a period before the pass for
  // the refresh it wants starts (Pacing::release), and arms a wakeup for the next. Called when a
  // commit's time becomes known, and by that wakeup, with the time it was set for. See
  // services/windows.md, Showing a frame at a time.
  void releaseTimed(uint64_t due = 0);
  desktop::base::Task wakeTimed();

  // The latest refresh of the output window `identifier` is on, zero for none (Window.refreshed):
  // only a GPU pass sees its present reach the screen.
  uint64_t refreshOf(uint32_t identifier);

  // Logs each commit that has waited longer than kStaleCommit for its answer, once.
  void noteStaleCommits();

  Entry *entryFor(uint32_t identifier);

  // Whether the window with keyboard focus is drawn by the program drawing `window`, which is
  // when `window` may use the clipboard. See services/windows.md, Clipboard.
  bool focusedProgram(uint32_t window);

  // The clipboard (ClipboardHost). writeClipboard makes a copy of `window`'s what the clipboard
  // holds, or clears it for null, and tells the focused program; a copy that `expires` is cleared
  // that many microseconds later if the clipboard still holds it.
  std::shared_ptr<const desktop::compositor::Clip> clipboard() const override {
    const auto *entry = history_.current();
    return entry ? entry->data : nullptr;
  }
  uint64_t clipboardGeneration() const override { return clipboardGeneration_; }
  desktop::base::Async<bool> writeClipboard(uint32_t window,
                                            std::shared_ptr<const desktop::compositor::Clip> clip,
                                            desktop::window::ClipboardKeep keep,
                                            uint64_t expires) override;
  desktop::base::Worker &clips() override { return clips_; }
  desktop::base::AsyncMutex &clipboardTurn() override { return clipboardTurn_; }

  // Tells the focused window's program the clipboard changed, unless it was told of this
  // generation already (Window's clipboardChanged).
  void tellClipboard();

  // What the clipboard holds changed: a new generation, the focused program told, and the
  // history's watchers answered.
  void clipboardChanged();

  // Answers the history's watchers whose generation is not its own.
  void answerClipboardHistory();

  // Sends the current window `event`, a paste or text to insert, once it has the focus again, as
  // the surface it was asked for from closes. One asked for before and not yet sent is dropped.
  void insertInto(uint32_t window, desktop::compositor::Event event);

  // Sends what insertInto keeps, once its window has the focus again; drops it once it is too late
  // or focus went to another window.
  void deliverInsertion();

  // Clears the clipboard once its expiry comes, if it still holds the write that set it.
  desktop::base::Task expireClipboard();

  // The program drawing the window with keyboard focus, by its session, or zero for none.
  uint64_t focusedSession();

  // Follows the focus from program to program, so Activations knows when it left each.
  void noteFocus();

  // Whether `window`, just made, takes the focus as it opens (Activations::takesFocus).
  bool takesFocus(uint32_t window);

  // Leaves `window`, just placed without the focus, where it does not cover what a person is
  // using: in a stack, a tab behind the one `shownBefore` says the stack showed, asking for
  // attention; floating, beneath the focused window when that floats too; and not fullscreen.
  void placeBehind(uint32_t window, const std::vector<uint32_t> &shownBefore);

  // Brings a window forward as a person choosing it would: its workspace is shown, it is the tab
  // its stack shows, another window's fullscreen there ends, and it takes the focus.
  void bringForward(uint32_t window);

  // Whether the program drawing `window` may offer files cut, copied or dragged: whether it sees
  // each of `paths` whole, and may change them where `write`, which the Open service answers
  // (Open.sees). See services/windows.md, Files cut and copied.
  desktop::base::Async<desktop::SystemCallError> offers(uint32_t window,
                                                        std::vector<std::string> paths, bool write);

  // Serves a window on another channel, for Window.connect.
  desktop::ChannelHandle connectWindow(uint32_t identifier, desktop::SystemCallError &error);

  // Embeds a surface in a window, for Window.embed, its buffers paid for by `payer`, setting
  // `surface` to its identifier; and puts one where a commit of the window's placed it.
  desktop::ChannelHandle embedSurface(uint32_t window, Payer payer, uint32_t &surface,
                                      desktop::SystemCallError &error);
  void placeSurface(uint32_t window, uint32_t surface, Rectangle area);

  // Calls `each` with a window's service and those of the surfaces embedded in it, which go
  // through the same passes.
  template <typename Each> static void services(Entry &entry, Each each) {
    each(*entry.service);
    for (auto &embedded : entry.embedded) {
      each(*embedded.service);
    }
  }

  desktop::base::Executor &executor_;

  // Threads for what would otherwise hold up every frame: reading and writing the compositor's
  // files; copying, checking and comparing large clips; and making wallpapers and the memory of
  // screenshots. Apart, so a paste waits on neither the disk nor a picture. See
  // services/windows.md, Work beside composition.
  desktop::base::Worker &files_;
  desktop::base::Worker clips_{executor_, "clipboard"};
  desktop::base::Worker pictures_{executor_, "pictures"};

  // The outputs composed onto, each on the GPU where it can. Declared before the windows, which
  // hold the GPU's images, so they are destroyed after them. See Output.
  std::vector<std::unique_ptr<Output>> outputs_;
  Output &out() { return *outputs_.front(); }
  const Output &out() const { return *outputs_.front(); }
  bool primary(const Output &output) const { return &output == outputs_.front().get(); }
  Output *outputFor(uint32_t identifier);

  // The number Workspaces knows an output by: its place among outputs_, which keeps every output
  // once seen. The first's is 0.
  uint32_t keyOf(const Output &output) const;
  Output &outputAt(uint32_t key) { return *outputs_[key]; }
  const Output &outputAt(uint32_t key) const { return *outputs_[key]; }

  // The output a window is on: its workspace's, its owner's for a popup, its window's for a HUD
  // surface over one, the one under the pointer for a drag's icon, the first's for the panel, and
  // otherwise the one it opened on. sceneOf is that output's scene.
  uint32_t outputOf(uint32_t window);
  Scene &sceneOf(uint32_t window) { return outputAt(outputOf(window)).scene; }

  // The output the shared pixel at (x, y) is on, or else the current output.
  uint32_t outputUnder(int32_t x, int32_t y) const;

  // How much of an output is above its windows, in logical units: its panel, and without one the
  // rows beside the camera in its display, if it has one.
  uint32_t reservedOn(uint32_t key) const;

  // How tall a panel is on an output: panelHeight_, or as tall as the rows beside a camera, in
  // which it is. And those rows, which are none on an output without a camera.
  uint32_t panelHeightOn(const Output &output) const;
  static uint32_t cameraRowsOn(const Output &output);

  // The primary output: where the panel is and where an output going away gives its workspaces. The
  // built-in display while it is in use, and otherwise the first in use.
  uint32_t primaryKey() const { return workspaces_.outputs().front(); }

  // Whether an output shows workspaces: lit and composed onto, unless it is the built-in display
  // with its lid closed while another display is in use. See followLid().
  bool inUse(uint32_t key) const;

  // Decides from the lid and the outputs in use whether the built-in display is away: its lid
  // closed while another display is in use, when it goes as an unplugged display goes, and the
  // others go on as if no lid had closed. Without another, a closed lid blanks every output, as
  // Idle decides. Called whenever either changes; it arranges when the answer changes, and moves
  // the idle countdown, since telling Idle of the lid gives it a deadline or takes it away.
  void followLid();

  // An output's rectangle in the logical units of the space every output shares, which overlays are
  // placed and held in.
  Rectangle logicalArea(uint32_t key) const;

  // The same without the rows beside a camera, where menus and popups do not go.
  Rectangle clearArea(uint32_t key) const;

  // The space every output shares counts in pixels at the system scale, scale_: the seat keeps the
  // pointer in it, and windows' frames and content are placed in it for input. An output at its own
  // scale covers its logical size there, more or fewer pixels than it has, so the pointer crosses
  // the same logical distance on each. These convert between an output's own pixels, which its
  // scene draws in, and that space: a length, a rectangle (offset by the output's corner, and
  // converted by its edges, so neighbors still meet), and the output's whole area. An output at the
  // system scale has its own pixels there unchanged.
  int32_t toShared(const Output &output, int32_t own) const;
  int32_t toOwn(const Output &output, int32_t shared) const;
  Rectangle toShared(const Output &output, const Rectangle &own) const;
  Rectangle toOwn(const Output &output, const Rectangle &shared) const;
  Rectangle sharedArea(const Output &output) const;
  // An overlay's area in an output's own pixels, for `logical`, in the logical units every output
  // shares: its corner through the shared space, and its size from its logical size at the
  // output's scale, so the window is told at least the size it asked for. Converting its far edges
  // as well, as toOwn does, rounds each down and can leave it a logical unit short, as at 125%
  // under a system scale of 200%.
  Rectangle overlayArea(const Output &output, const Rectangle &logical) const;

  // The scale an output's display is drawn at (displayScale), and a change of it applied: the
  // output's caption face, scene and windows done again at the new scale.
  uint32_t scaleFor(const Output &output) const;
  // A display, as deciding how an output shows it needs it: its identity, what its EDID says of its
  // colors, and whether it is a window on a host.
  struct DisplayFacts {
    std::string identity;
    std::optional<desktop::display::EdidColor> edidColor;
    bool emulated = false;
  };
  static DisplayFacts factsOf(const Output &output);
  // What a display is taken to show, out of HDR, and setting an output's, which logs a change and
  // has the display engine convert to it (sendColor).
  desktop::display::color::Characterization colorFor(const DisplayFacts &display) const;
  void applyColor(Output &output, const desktop::display::color::Characterization &color);

  // An output lit in HDR: what its display is sent and told to expect, and the range it shows. See
  // services/color.md, HDR displays.
  struct Hdr {
    desktop::display::color::HdrDisplay display;
    desktop::display::color::HdrRange range;
    bool operator==(const Hdr &) const = default;
  };
  // How a display that takes HDR is shown in it.
  Hdr hdrFor(const DisplayFacts &display) const;
  // What the output's colors are taken to be: its display's own, or in HDR the ones it is sent.
  static desktop::display::color::Characterization shownAs(const Output &output);

  // What a display engine converts for: what the display shows, how it is lit in HDR if it is, the
  // night light's temperature, and for a panel composed with room above white (PanelHeadroom), how
  // many times ordinary white its backlight gives.
  struct Conversion {
    desktop::display::color::Characterization color;
    std::optional<Hdr> hdr;
    double kelvin = desktop::display::color::kNeutralKelvin;
    std::optional<double> room;
    bool operator==(const Conversion &) const = default;
  };
  Conversion conversionOf(const Output &output) const;
  static std::optional<desktop::display::color::Matrix>
  fillConversion(::ColorTransform::Builder transform, const Conversion &conversion);
  // Gives the output's display engine the conversion from what the output composes in to its
  // display, warmed by the night light, unless it was given it already, converts nothing or is
  // being given it with a new mode (light). See services/color.md, The display engine.
  void sendColor(Output &output);
  // The space the output's CPU surface composes in: sRGB, or the display's own where it is wide,
  // where its display engine converts to the display; the display's own, warmed by the night light,
  // so composing converts to it, where none does; and in HDR, hdrSpaceOf. And recolor, which sends
  // the engine's conversion or composes in a new space, redrawn whole.
  sk_sp<SkColorSpace> compositionSpaceOf(const Output &output) const;
  void recolor(Output &output);
  // Composes the output in `space`, which its swapchain or CPU surface already takes, redrawn
  // whole.
  void composeIn(Output &output, sk_sp<SkColorSpace> space);

  // HDR on the built-in panel, by raising its backlight while an HDR window is on the screen
  // (headroom.h). See services/color.md, HDR on the built-in panel.
  //
  // Whether the output is a panel that can: one whose backlight's light is known, composing in its
  // own primaries on the GPU in ten bits, with an engine that converts. What it is now; and whether
  // an HDR window is on it.
  bool takesHeadroom(const Output &output) const;
  desktop::compositor::PanelHeadroom::Panel panelOf(const Output &output) const;
  bool showsBright(const Output &output);
  // Something the panel's headroom depends on may have changed: the windows, the brightness, the
  // battery or the settings.
  void followHeadroom(Output &output);
  // Moves the backlight and the engine's conversion as the headroom says, and the output into the
  // range that has room above white and out of it, until nothing is due.
  desktop::base::Task moveHeadroom(Output &output);
  // Composes in that range, or no longer, from the next picture on, which the engine converts
  // accordingly from the same frame. With nothing drawn or queued. Always true.
  desktop::base::Async<bool> switchRange(Output &output);
  // Back to ordinary range at once, from the next picture on, which the caller has composed in it.
  // Whether the output was out of it.
  bool dropHeadroom(Output &output);
  // Whether the output draws nothing for now: it is being lit another way, or is about to compose
  // in another range.
  static bool held(const Output &output) { return output.relighting || output.switching; }
  // What the output's windows are told of its composition (WindowService::compose), and telling
  // them.
  desktop::compositor::WindowService::Composition compositionOf(const Output &output) const;
  void composeWindows(Output &output);
  // With `withPicture`, from the next picture on.
  desktop::base::Task convertColor(uint32_t identifier, Conversion conversion, bool announce,
                                   bool withPicture = false);
  void applyScale(Output &output, uint32_t scale);
  std::function<std::optional<uint32_t>(const std::string &)> chosenScale_;
  std::function<std::optional<desktop::compositor::ChosenMode>(const std::string &)> chosenMode_;
  std::function<std::string(const std::string &)> chosenColor_;
  std::function<bool(const std::string &)> chosenVariableRefresh_;
  std::function<desktop::compositor::ChosenHdr(const std::string &)> chosenHdr_;
  // The displays, by identity, that could not be lit in HDR, which are lit without it until they
  // are plugged in again or the displays' settings change.
  std::set<std::string> hdrRefused_;
  // Display profiles read, by the name chosen, or why each could not be; forgotten when the
  // displays' settings change, so a profile replaced under the same name is read again then.
  mutable std::map<std::string,
                   std::variant<desktop::display::color::Characterization, std::string>>
      profiles_;
  const std::variant<desktop::display::color::Characterization, std::string> &
  profileNamed(const std::string &name) const;
  // The display engine, once followOutputs has it, which outputs are lit through.
  desktop::rpc::Display::Client *engine_ = nullptr;
  // Each output's scale decided again.
  void rescaleOutputs();
  // The mode of `modes` the display with `identity` is to be lit at.
  std::optional<desktop::compositor::DisplayMode>
  wantedMode(const std::string &identity,
             const std::vector<desktop::compositor::DisplayMode> &modes) const;
  // Lights each lit output whose display was chosen another mode at that mode.
  desktop::base::Task relight();
  // Lights output `identifier`, showing `display`, at `mode`, and without HDR where it cannot be
  // lit in it. Going between HDR and not, the engine's conversion goes with the mode, and nothing
  // is drawn from before the engine is asked until it answers, so no frame composed for one is
  // shown in the other. False if the engine would not light it.
  desktop::base::Async<bool> light(uint32_t identifier, DisplayFacts display,
                                   desktop::compositor::DisplayMode mode);

  // A point of the shared pixel space in logical units of an output's workspace area, whose origin
  // is below its panel.
  int32_t workspaceX(uint32_t key, int32_t x) const;
  int32_t workspaceY(uint32_t key, int32_t y) const;

  // Window buffers in ordinary pages, drawn on the CPU.
  desktop::compositor::RasterBuffers rasterBuffers_;

  // The GPU every output composing on the GPU shares, and whether outputs compose on the GPU where
  // they can, as chooseBackend decides. See desktop::compositor::GpuDevice.
  std::shared_ptr<desktop::compositor::GpuDevice> gpuDevice_;
  bool gpuWanted_ = false;

  // When a pass last drew on the GPU and when the GPU was last trimmed after one, in microseconds
  // on the monotonic clock; whether trimGpuWhenIdle runs, with its timer; and whether
  // trimGpuUnderPressure does.
  uint64_t gpuWorkedAt_ = 0;
  uint64_t gpuTrimmedAt_ = 0;
  bool gpuIdleTrimming_ = false;
  desktop::base::Timer gpuIdleTimer_;
  bool gpuPressureWatched_ = false;

  // Whether the GPU failed, so the desktop is drawn on the CPU: at startup, with a GPU the
  // compositor composes on elsewhere (findFailedGpu), or for a lit output that did not come back to
  // it. Not where the machine has no such GPU, or the boot command line asks for the CPU. The crash
  // reporter shows it; followGpu tells it of each change.
  bool gpuUnopened_ = false;
  bool gpuFailedAtStart_ = false;
  bool gpuFailureTold_ = false;
  bool tellingGpuFailure_ = false;
  bool gpuFailed() const;
  void followGpu();
  desktop::base::Task findFailedGpu(desktop::rpc::Display::Client &engine);
  desktop::base::Task tellGpuFailure();

  // Whether the last output to stop composing on the GPU was reopening (Leaving::kReopening), so
  // the next openGpu keeps the device, and the buffers made through it are still sampled rather
  // than mirrored.
  bool gpuReopening_ = false;

  // The buffer a pass of an output's may show as it is in place of composing: the one that alone
  // makes up the output, if the display has not refused it, with its window in `window`. Null
  // otherwise.
  std::shared_ptr<desktop::compositor::Scanout> scanout(const Output &output,
                                                        uint32_t &window) const;

  uint32_t scale_;
  desktop::ui::Appearance appearance_;

  // The wallpaper file's bytes and the path they were read from. Read when the appearance names
  // another path, or again after a read that failed, so a file changed in place shows once the
  // setting next changes. See rewallpaper().
  std::string wallpaperPath_;
  sk_sp<SkData> wallpaperFile_;

  // A wallpaper an output is to show: the picture's path, and what it is composed for.
  struct WantedWallpaper {
    std::string image;
    uint32_t width, height, scale;
    desktop::ui::Wallpaper::Placement placement;
    uint32_t color;
    bool operator==(const WantedWallpaper &) const = default;
  };

  // One composed, with the file's bytes, or null for what failed and why.
  struct ComposedWallpaper {
    sk_sp<SkData> file;
    sk_sp<SkImage> picture;
    std::string why;
  };

  // Composes one, reading its file unless `file` has its bytes. Takes as long as that does.
  static ComposedWallpaper composed(const WantedWallpaper &wanted, sk_sp<SkData> file);

  // Gives an output's scene what was composed for it, or the desktop color for what failed.
  void showWallpaper(Output &output, ComposedWallpaper composed);

  // The caption font, opened again only when the appearance names another. The mapping must outlive
  // every face made from it, since a Face reads the bytes without owning them, so the two are
  // declared in this order.
  // The installed family captions are drawn in, empty when none is, and the caption text at the
  // current scale.
  std::string titleFamily_;

  // Whether loadTitles() is running, and whether it has loaded the caption font.
  bool loadingTitles_ = false;
  bool titleFontLoaded_ = false;

  // The panel's height in logical units, as panelHeightFor makes it for the UI font.
  uint32_t panelHeight_ = kPanelHeight;

  // The frame pictures, opened once. The Scene copies the icons it needs each time it is attached,
  // so the set only needs to last until then.
  std::unique_ptr<desktop::drawing::Icons> windowIcons_;

  // Every cursor in the Cursors set, by name, built once, since the cursor changes whenever the
  // pointer crosses an edge. These names are what Window.setCursor accepts.
  std::map<std::string, Scene::Cursor, std::less<>> cursors_;

  // The cursor the scene is showing. Empty until the first recursor().
  std::string shown_;
  // The client picture shown instead of the named cursor, when engaged.
  std::optional<std::shared_ptr<const Scene::Picture>> shownPicture_;

  // The content cursor a mouse last showed, and the window it was over. While a finger has the
  // pointer in that window, what the client chooses is for the finger, so the cursor keeps this
  // unless the client hides it.
  struct ContentCursor {
    uint32_t window = 0;
    std::string name;
    std::optional<std::shared_ptr<const Scene::Picture>> picture;
  };
  ContentCursor mouseContent_;

  // One overlay and its client-chosen position in logical units. A vector rather than a map, since
  // there are only a few and the order is draw order.
  struct Overlay {
    uint32_t window = 0;
    Rectangle area;
  };

  // An overlay's record, or null for a window that is not one.
  const Overlay *overlayFor(uint32_t identifier) const;

  // The clipboard's history, whose current entry is what the clipboard holds, and the clipboard's
  // generation, which changes whenever what it holds does. See services/windows.md, Clipboard and
  // Clipboard history.
  desktop::compositor::ClipboardHistory<desktop::compositor::Clip> history_;
  uint64_t clipboardGeneration_ = 0;
  desktop::base::AsyncMutex clipboardTurn_{executor_};

  // Compositor.clipboardHistory calls waiting for the history to change.
  struct ClipboardHistoryWait {
    desktop::rpc::Compositor::ClipboardHistoryContext context;
    uint64_t since;
  };
  std::vector<ClipboardHistoryWait> clipboardHistoryWaits_;

  // The pinned copies kept under /User, once keepPinnedCopies() starts it, and what it keeps of
  // each pinned entry, by the entry's identifier.
  std::unique_ptr<desktop::compositor::ClipboardPins> pins_;
  std::map<uint64_t, desktop::compositor::PinnedCopy> pinned_;

  // Held while an entry is pinned, unpinned or forgotten and the files under /User follow, which
  // the three below do, so they finish in the order they were asked.
  desktop::base::AsyncMutex pinning_{executor_};

  // Adds what the index held to the history, and keeps what was pinned before it was read.
  desktop::base::Task restorePinned(std::vector<desktop::compositor::PinnedCopy> copies);

  // Rewrites the pinned copies' index to hold the pinned entries, in the history's order.
  desktop::base::Async<bool> savePinned();

  // Keeps an entry pinned just now under /User, or forgets one unpinned or removed.
  desktop::base::Async<bool> keepPinned(uint64_t id);
  desktop::base::Async<bool> forgetPinned(uint64_t id);

  // Whether the program that copied `entry`'s file list may still offer it, as it may when it is
  // written: true without one, false once that program has ended.
  desktop::base::Async<bool> mayOfferAgain(uint64_t entry);

  // The Open service's answer to whether the program `session` may offer `paths`, to change them
  // where `write`; see offers.
  desktop::base::Async<desktop::SystemCallError>
  sessionOffers(uint64_t session, std::vector<std::string> paths, bool write);

  // A paste a history entry's use asked for, or text to insert: the event, and the window it goes
  // to, once that has the focus again, until when on the monotonic clock. Window zero for none.
  struct Insertion {
    uint32_t into = 0;
    uint64_t until = 0;
    desktop::compositor::Event event;
  };
  Insertion insertion_;

  // When the clipboard is cleared, on the monotonic clock in microseconds, if it still holds the
  // entry that asked for it then; zero for never. A task waits while one is set.
  uint64_t clipboardExpiry_ = 0;
  uint64_t expiringEntry_ = 0;
  bool clipboardExpiring_ = false;
  desktop::base::Timer clipboardTimer_;

  // The generation each program, by name, was last told of with clipboardChanged, at most
  // kMaximumTold of them, the most recently told last.
  static constexpr size_t kMaximumTold = 64;
  std::vector<std::pair<std::string, uint64_t>> clipboardTold_;

  // The drag under way: what it holds, and the window drawing its icon, if it has one, with the
  // icon's size and the point of it on the pointer's tip, in logical units. Then what the last drag
  // dropped, and the window it was dropped on, which may read it until another drag starts. See
  // services/windows.md, Drag and drop.
  std::shared_ptr<const desktop::compositor::Clip> dragItems_;
  uint32_t dragIcon_ = 0;
  uint32_t dragIconWidth_ = 0;
  uint32_t dragIconHeight_ = 0;
  uint32_t dragHotspotX_ = 0;
  uint32_t dragHotspotY_ = 0;
  std::shared_ptr<const desktop::compositor::Clip> dropItems_;
  uint32_t dropTarget_ = 0;

  // The files the drag under way hands over and the session of the program dragging them, and the
  // drops whose files are still being given (giveDropped), which a target's reading waits for.
  std::vector<desktop::window::DragFile> dragFiles_;
  uint64_t dragSession_ = 0;
  unsigned giving_ = 0;
  desktop::base::Waiters given_{executor_};

  // Has the Open service give the program `target` names the files `source`'s program dragged.
  desktop::base::Task giveDropped(uint64_t target, uint64_t source,
                                  std::vector<desktop::window::DragFile> files);

  // Where a drag's icon goes for the pointer where it is now, in logical units, held on screen.
  Rectangle dragIconArea() const;
  // Moves the icon to follow the pointer, drawing it above everything.
  void moveDragIcon();
  // A drag ended: its icon is taken off the screen, and its items go to `target` if it was dropped
  // there, or nowhere.
  void endDrag(uint32_t target);

  // Carrying a window (services/windows.md, Carrying a window). A place is a point of a
  // workspace, in the logical units of its area below the panel; what dropping a window there
  // does is decided as the window goes, since the arrangement may have changed by then.
  struct Place {
    uint32_t workspace = 0;
    int32_t x = 0;
    int32_t y = 0;
  };
  // Where a window carried to the pointer would go if it were released now, with `key` set to the
  // output it is over and `shown` to where it would go there, in that output's pixels; nothing
  // over the panel, a fullscreen workspace, or nowhere a window could go.
  std::optional<Place> carriedPlace(uint32_t &key, Rectangle &shown);
  // Shows where the window the drag under way carries would go while nothing takes the drag, and
  // its icon only then.
  void followCarried();
  // Moves `window`, tiled or floating, to `place`, as dropping its caption there would, and focuses
  // it. False, changing nothing, where the workspace has gone.
  bool placeAt(uint32_t window, const Place &place);

  // Whether the drag under way carries a window, whether it shows where that window would go, and
  // the places drags that carried one left.
  bool dragCarries_ = false;
  bool carriedShown_ = false;
  desktop::compositor::Placements<Place> placements_;

  // Which Shift and Control keys are down, which narrow what a drag offers.
  bool leftShift_ = false;
  bool rightShift_ = false;
  bool leftControl_ = false;
  bool rightControl_ = false;

  // Every window with a frame, in the tree or floating in one of these, and which is shown. See
  // services/windows.md, Workspaces.
  desktop::compositor::Workspaces workspaces_;
  Seat seat_;
  std::vector<Entry> windows_;

  // The programs allowed to bring one of their windows forward. See activate.
  desktop::compositor::Activations activations_;

  // The program with the focus when noteFocus last looked.
  uint64_t focusedSession_ = 0;

  // What noteLaunchers recorded, oldest first, at most kMaximumLineages.
  static constexpr size_t kMaximumLineages = 256;
  std::vector<std::pair<uint64_t, std::vector<uint64_t>>> lineages_;
  std::vector<Overlay> overlays_;
  uint32_t trusted_ = 0;
  uint32_t nextWindow_ = 1;

  // The locked session: whether it is locked, counted from 1 by each change, the lock screen, and
  // the window that had focus when it locked, which gets it back. Compositor.locked calls wait for
  // a change.
  bool locked_ = false;
  uint32_t lockedGeneration_ = 1;
  uint32_t lockWindow_ = 0;
  uint32_t lockedFocus_ = 0;
  struct LockedWait {
    desktop::rpc::Compositor::LockedContext context;
    uint32_t since = 0;
  };
  std::vector<LockedWait> lockedWaits_;

  // The items applications put on the bar that the desktop has not taken, oldest first, and the
  // desktop's call waiting for one.
  static constexpr size_t kMostOfferedItems = 16;
  struct OfferedItem {
    std::string application;
    uint64_t session;
    bool interrupts;
    desktop::base::Channel item;
  };
  std::deque<OfferedItem> offeredItems_;
  std::optional<desktop::rpc::Compositor::NextBarItemContext> barItemWait_;

  // What each connection plays, and for each that has said or asked for a media key, the keys it
  // has not yet asked for, oldest first, and its call waiting for one.
  static constexpr size_t kMostMediaKeys = 16;
  struct MediaKeys {
    std::deque<::MediaKey> pressed;
    std::optional<desktop::rpc::Compositor::MediaKeyContext> wait;
  };
  desktop::compositor::MediaPlayers players_;
  struct PlayingWait {
    desktop::rpc::Compositor::PlayingContext context;
  };
  bool playing_ = false;
  uint32_t playingGeneration_ = 1;
  std::vector<PlayingWait> playingWaits_;

  // What rankPrograms has given each program, the process it ranked for each, whether ranking was
  // refused (logged once), and the timer that wakes it when one falls to long hidden.
  desktop::compositor::Bands bands_;
  std::map<uint64_t, Payer> rankedPayers_;
  bool bandRefused_ = false;
  desktop::base::Timer bandsTimer_;
  bool bandsArmed_ = false;
  std::map<const desktop::base::rpc::Server *, MediaKeys> mediaKeys_;
  void giveMediaKey(const desktop::base::rpc::Server *player, ::MediaKey key);
  void playersChanged();
  void answerPlaying(PlayingWait &wait);
  void dropEndedPlayers();
  void answerMediaKey(MediaKeys &keys);

  // The programs holding the display, sorted, and the connection that named them, which takes them
  // with it when it closes; those of them showing a window, counted from 1 by each change; and the
  // Compositor.displayHolders calls waiting for one.
  std::vector<uint64_t> displayHolders_;
  const desktop::base::rpc::Server *displayHoldersFrom_ = nullptr;
  std::vector<uint64_t> displayShowing_;
  uint64_t displayShowingCount_ = 1;
  struct DisplayHoldersWait {
    desktop::rpc::Compositor::DisplayHoldersContext context;
    uint64_t seen = 0;
  };
  std::vector<DisplayHoldersWait> displayHoldersWaits_;

  // How long a dragged window has been held over a panel's workspace target, and the timer that
  // shows its workspace when it is due.
  desktop::compositor::Spring spring_;
  desktop::base::Timer springTimer_;
  bool springWatching_ = false;

  // When the guide to the keys is due, while a Super key is held alone; whether its timer is being
  // waited on; and whether the panel was told to show it.
  uint64_t guideDue_ = 0;
  desktop::base::Timer guideTimer_;
  bool guideWatching_ = false;
  bool guideShown_ = false;

  // See arrived().
  uint64_t inputTime_ = 0;

  // Compositor.redraw calls, answered like commits: those carried by a pass once it has presented.
  struct Redraw {
    desktop::rpc::Compositor::RedrawContext context;
    // The pass that carried it, or zero before one has.
    uint64_t carried = 0;
  };

  // GPU presents not yet on the screen, oldest first: each with the pass whose commits it answers
  // and, for a pass that drew, its record, finished when it is shown. A pass that drew nothing
  // waits on the newest present before it.
  struct Queued {
    uint64_t present = 0;
    uint64_t pass = 0;
    uint64_t composited = 0;
    std::optional<Pass> record;
    // The refresh the pass aimed for, or zero, and what it cost the CPU up to submitting it.
    uint64_t refresh = 0;
    uint64_t cost = 0;
    // When it was due to start: when a commit whose time had come was to enter the scene, or else
    // when it did start.
    uint64_t due = 0;
  };

  // Blanking for inactivity or a closed lid. The timer is armed only while watchIdle runs; input
  // does not rearm it: watchIdle rereads the deadline when it fires, so a stream of pointer reports
  // costs one clock read per batch rather than a timer call.
  desktop::compositor::Idle idle_{0, monotonicNow()};

  // The Super keys and what is typed while one is held, which are the compositor's rather than any
  // window's.
  desktop::compositor::Shortcuts shortcuts_ = makeShortcuts();

  // The seat's keyboard layout and its Shift and Caps Lock state: the text sent with each key.
  desktop::window::Keymap keymap_;
  // Wakes a pass for a hidden tab's commit held back by carries().
  desktop::base::Timer hiddenTimer_;
  bool hiddenArmed_ = false;
  // Wakes releaseTimed for the next commit asking for a time, and when it is armed for.
  desktop::base::Timer timedTimer_;
  bool timedArmed_ = false;
  uint64_t timedDue_ = 0;

  desktop::base::Timer idleTimer_;
  bool idleWatching_ = false;

  // The lid as the firmware last read it, once it has, and whether the built-in display is away:
  // its lid closed while another display is in use. See followLid().
  std::optional<bool> lidOpen_;
  bool lidAway_ = false;

  // The night light: its settings, the time zone and where zone1970.tab places it, the color
  // temperature outputs are warmed to now (kNeutralKelvin when it is off), and followNight's timer,
  // which a change of settings sets off early.
  NightSettings night_;
  std::string zone_;
  std::optional<desktop::compositor::night::Place> place_;
  double nightKelvin_ = desktop::display::color::kNeutralKelvin;
  desktop::base::Timer nightTimer_;
  bool nightFollowing_ = false;
  desktop::base::Task followNight();
  desktop::compositor::night::State nightNow() const;
  // Sets followNight's timer off now, when it runs, to work out again whether it is night.
  void recheckNight();

  // What Compositor.outputs reports, and the generation it reports it at, which changes with it.
  struct OutputUse {
    uint32_t identifier;
    std::string connector;
    std::string identity;
    std::string name;
    bool builtIn;
    bool inUse;
    Rectangle area;
    uint32_t scale;
    uint32_t pixelWidth;
    uint32_t pixelHeight;
    uint32_t refreshMillihertz;
    // The slowest refresh rate its mode offers with variable refresh, and whether it is lit with
    // it.
    uint32_t slowestRefreshMillihertz;
    bool variableRefresh;
    std::vector<desktop::compositor::DisplayMode> modes;
    desktop::display::color::Characterization color;
    uint32_t widthMillimeters;
    uint32_t heightMillimeters;
    std::vector<uint32_t> scales;
    // Whether its display offers HDR at its mode and is lit in it, and the range it shows in it.
    bool hdrOffered;
    bool hdrOn;
    desktop::display::color::HdrRange hdrRange;
    // What a camera takes of it, across.
    uint32_t cameraLeft;
    uint32_t cameraWidth;
    bool operator==(const OutputUse &) const = default;
  };
  std::vector<OutputUse> outputUses_;
  uint32_t outputsGeneration_ = 1;
  struct OutputsWait {
    desktop::rpc::Compositor::OutputsContext context;
    uint32_t since;
  };
  std::vector<OutputsWait> outputsWaits_;

  std::vector<std::pair<uint64_t, PointerUse>> pointerUses_;
  uint64_t nextPointer_ = 1;
  uint32_t pointersGeneration_ = 1;
  struct PointersWait {
    desktop::rpc::Compositor::PointersContext context;
    uint32_t since;
  };
  std::vector<PointersWait> pointersWaits_;

  std::function<void(bool)> brightnessKey_;
  std::function<void(SoundKey)> soundKey_;
  std::function<void(bool)> capsLocked_;
  std::function<void()> brightened_;

  // Whether the display has a backlight, which is unknown until it answers the probe.
  enum class Backlight { kUnknown, kPresent, kAbsent };
  Backlight backlight_ = Backlight::kUnknown;

  // The brightness as a percentage, none until the settings or the display give one, and its
  // generation, counted from 1.
  std::optional<double> brightnessPercent_;
  uint32_t brightnessGeneration_ = 1;
  // The display's light at level 0 as a share of its brightest, zero where it does not say.
  double dimmest_ = 0;
  bool onBattery_ = false;

  // The percentage the backlight is lit at, which eases to brightnessPercent_, or to a share of it
  // while the screen is dimmed; and whether moveBacklight is running, with its timer.
  desktop::drawing::Transition lit_;
  bool dimmed_ = false;
  bool movingBacklight_ = false;
  desktop::base::Timer backlightTimer_;

  // The level to send next, and whether sendBrightness is running.
  std::optional<uint16_t> brightness_;
  bool brightening_ = false;
  // probeBacklight's calls, so an answer from a display the first output no longer shows is not
  // taken.
  uint32_t backlightProbes_ = 0;

  // Compositor.brightness calls waiting for a change, or for the display to answer the probe.
  struct BrightnessWait {
    desktop::rpc::Compositor::BrightnessContext context;
    uint32_t since = 0;
  };
  std::vector<BrightnessWait> brightnessWaits_;

  // Compositor.workspaces calls waiting for a change.
  struct WorkspacesWait {
    desktop::rpc::Compositor::WorkspacesContext context;
    uint32_t since = 0;
  };
  std::vector<WorkspacesWait> workspacesWaits_;

  // How many windows each workspace held at the last arrangement, in order, which a change to
  // counts as a change to the workspaces.
  std::vector<uint32_t> held_;

  // Counts the windows each workspace holds, and answers the workspace waits if that changed.
  void countWindows();

  // The current window, as Compositor.current reports it, what it said, its generation, counted
  // from 1, and the calls waiting for a change.
  uint32_t current_ = 0;
  std::string currentTitle_;
  std::string currentApplication_;
  uint32_t currentOutput_ = 0;
  uint32_t currentGeneration_ = 1;
  struct CurrentWait {
    desktop::rpc::Compositor::CurrentContext context;
    uint32_t since = 0;
  };
  std::vector<CurrentWait> currentWaits_;

  // Follows focus and the current window's title, answering the waits when either changed what
  // Compositor.current reports. Called whenever focus is delivered, after every arrangement and on
  // every wake, which is cheap enough: a few lookups and a comparison.
  void noticeCurrent();
  void noticeCurrentWindow();
  void answerCurrent();

  // What Compositor.windows lists, a hash of it, its generation, counted from 1, and the calls
  // waiting for a change. noticeCurrent notices changes too, hashing the list rather than building
  // it.
  struct Listed {
    uint32_t identifier = 0;
    ::WindowKind kind = ::WindowKind::WINDOW;
    uint32_t owner = 0;
    const Entry *entry = nullptr;
    bool focused = false, current = false, shown = false;
    uint32_t workspace = 0;
  };
  std::vector<Listed> listed();
  size_t listedHash_ = 0;
  uint32_t windowsGeneration_ = 1;
  struct WindowsWait {
    desktop::rpc::Compositor::WindowsContext context;
    uint32_t since = 0;
  };
  std::vector<WindowsWait> windowsWaits_;
  void noticeWindows();
  void answerWindows();

  // What each window says it is doing, a hash of what Compositor.statuses lists of it, its
  // generation, counted from 1, and the calls waiting for a change, which noticeCurrent notices as
  // it does the list of windows.
  desktop::compositor::Statuses statuses_;
  std::function<bool(const std::string &)> interruptAllowed_;
  size_t statusesHash_ = 0;
  uint32_t statusesGeneration_ = 1;
  struct StatusesWait {
    desktop::rpc::Compositor::StatusesContext context;
    uint32_t since = 0;
  };
  std::vector<StatusesWait> statusesWaits_;

  // What waits for a person to be at a window, whose status says so. attended() answers those for
  // `window`, which a person is at or, if not `there`, has closed. windowAmong() is the window for
  // programs, or for an application's with none, or zero: the one a person is at, if it is one.
  struct Attending {
    desktop::rpc::Compositor::AttendContext context;
    uint32_t window = 0;
    std::string line;
  };
  std::vector<Attending> attending_;
  void attended(uint32_t window, bool there);
  void showAsked(uint32_t window);
  uint32_t windowAmong(const std::vector<uint64_t> &programs, const std::string &application);
  void noticeStatuses();
  bool mayInterrupt(const Entry &entry) const;
  void answerStatuses();

  // Windows without their programs (services/restore.md). settle() makes one asleep for the
  // arrangement being restored, and gives its identifier; fallAsleep() makes a window of a program
  // that crashed one; wakeAsleep() gives one the program that came back to it, whose window `woken`
  // serves; and sleeperOf() is what is saved of a window, or nothing for one that does not come
  // back.
  uint32_t settle(const desktop::compositor::Sleeper &sleeper);
  void fallAsleep(uint32_t window, const desktop::compositor::Sleeper &sleeper, uint64_t crash);
  void wakeAsleep(Entry &asleep, Entry woken);
  std::optional<desktop::compositor::Sleeper> sleeperOf(uint32_t window);

  // Forgets how a window's program comes back to it, as the window closes for good or its program
  // takes that back.
  void forgetRestore(Entry &entry);

  // Fills a sleeping window with the window face, in the scene it is placed in, until something
  // draws it.
  void blank(Entry &entry);

  // A sleeping window `identifier`, shown in `scene`; and the exchange of what serves `entry`, a
  // window that falls asleep or whose program came back, for `next`, which takes its place, focus
  // and all.
  Entry asleepEntry(uint32_t identifier, const desktop::compositor::Sleeper &sleeper, Scene &scene);
  void replace(Entry &entry, Entry next);

  // What served windows that fell asleep or whose programs came back, until its channels have
  // closed.
  std::vector<Entry> retired_;
  desktop::compositor::RestoreRecords records_{executor_};
  std::function<bool()> restoring_;

  // Whether windows were restored within kSettling, saved with them so that a restart in that time
  // starts no program: one may be what ended the last start.
  static constexpr auto kSettling = std::chrono::seconds(60);
  bool settling_ = false;
  desktop::base::Task endSettling();

  // A hash of what Compositor.asleep lists, its generation, counted from 1, and the calls waiting
  // for a change, which noticeCurrent notices as it does the list of windows.
  size_t asleepHash_ = 0;
  uint32_t asleepGeneration_ = 1;
  struct AsleepWait {
    desktop::rpc::Compositor::AsleepContext context;
    uint32_t since = 0;
  };
  std::vector<AsleepWait> asleepWaits_;
  void noticeAsleep();
  void answerAsleep();

  // The window a person is looking at: the one with the keyboard focus, or for a popup or a dialog,
  // the one it belongs to.
  uint32_t lookedAt();

  // Ends the status of the window a person is looking at, if it only says there is something to
  // see, and tells its program. Called as focus is delivered.
  void look();

  // Shows the line of a tab's status beneath the tab once a mouse's pointer has rested on it for
  // kTipDelay, and takes it away once the pointer leaves or presses, or the status ends. Called
  // after every report from a pointer and every change to the statuses.
  void followTip(bool pressed = false);
  desktop::base::Task watchTip();
  uint32_t tipWindow_ = 0;
  uint64_t tipDue_ = 0;
  bool tipShown_ = false;
  desktop::base::Timer tipTimer_;
  bool tipWatching_ = false;

  // What Compositor.highlight last asked for, in its window's logical units, and who asked, whose
  // connection closing takes it away. placeHighlight puts it in the scene, in output pixels, where
  // the window is now: called with every arrangement.
  struct Highlight {
    uint32_t window = 0;
    Rectangle area;
    const desktop::base::rpc::Server *caller = nullptr;
  };
  std::optional<Highlight> highlight_;

  // How far three fingers go, in millimeters past where their swipe began, before a switch the
  // workspaces do not follow them to.
  static constexpr double kSwipeStep = 5;

  // The swipe under way: the output it is on, the area its workspaces move in, whether they follow
  // the fingers, and the workspaces on either side, where there are any. `steps` is one that is
  // switched to at once, and `pictured` says the scene was given a picture of it.
  struct Swipe {
    struct Beside {
      std::optional<uint32_t> workspace;
      bool steps = false;
      bool pictured = false;
    };
    uint32_t output = 0;
    Rectangle area;
    bool follows = false;
    Beside before, after;
    desktop::compositor::WorkspaceSwipe motion;
  };
  std::optional<Swipe> swipe_;
  void placeHighlight();

  // A program lent a workspace (Compositor.lendWorkspace): the connection it asked on and its
  // session, what the workspace is named and which it is, or zero while it has none, the window it
  // shows a person, and the programs whose windows open there, each until a time.
  struct Borrower {
    const desktop::base::rpc::Server *caller = nullptr;
    uint64_t session = 0;
    std::string name;
    uint32_t workspace = 0;
    uint32_t window = 0;
    struct Opening {
      uint64_t session;
      uint64_t until;
    };
    std::vector<Opening> opening;
  };
  static constexpr size_t kMaximumOpenings = 64;
  std::vector<Borrower> borrowers_;
  Borrower *borrowerOn(const desktop::base::rpc::Server &caller);

  // The borrower a program is, or that shows a window of it, not counting the panel.
  Borrower *borrowerOf(uint64_t session);

  // The borrower whose workspace a window `session` opens without the focus goes to, or null.
  Borrower *borrowerFor(uint64_t session, uint64_t now);

  // The identifier of a borrower's workspace, or zero while it has none, as once a person has
  // deleted it; and its position, making it if it has none, or count() when there are as many as
  // there may be.
  uint32_t lentTo(const Borrower &borrower) const;
  size_t workspaceOf(Borrower &borrower);

  // Whether a borrower shows a window, or a dialog of it.
  bool used(uint32_t window);

  // Whether `session` was launched by the program `by`, directly or through others.
  bool launchedBy(uint64_t session, uint64_t by) const;

  // Sends each dialog to the workspace of the window it belongs to, after windows moved without
  // them.
  void gatherDialogs();

  // Arranges the output `key` after windows left or joined its workspaces: the focused window
  // stays focused and shown if it is still on screen, and otherwise `successor` takes the focus if
  // it is, or what the output shows would.
  void settleFocus(uint32_t key, uint32_t successor);

  // The screenshot whose selection a person is drawing, if one is. The pointer is withheld from
  // every window meanwhile (Seat::withholdPointer), and each output in use is shaded but for what
  // is selected (Scene::select).
  struct Selecting {
    desktop::rpc::Compositor::ScreenshotContext context;
    Payer payer;
    desktop::compositor::Selection selection;
  };
  std::optional<Selecting> selecting_;

  // Starts drawing one; follows the pointer, now that the seat has its report, with the button it
  // carried, if any; and ends it, giving back the pointer and taking the shade away.
  // cancelSelecting fails its call too, for anything that keeps it from being finished, and does
  // nothing when none is being drawn.
  void startSelecting(desktop::rpc::Compositor::ScreenshotContext context, Payer payer);
  void followSelecting(uint16_t button, uint8_t action);
  std::optional<Selecting> stopSelecting();
  void cancelSelecting();

  // Why `output` cannot be pictured now, or kSuccess.
  desktop::SystemCallError unpicturable(const Output &output) const;

  // The window a screenshot of the window is of, or zero; those it shows with it; and what a
  // screenshot of the screen leaves out, besides the cursor: what the desktop shows unasked over
  // everything, such as notifications and the guide to the keys, and a drag's icon.
  uint32_t pictured();
  std::vector<uint32_t> picturedWith(uint32_t window);
  std::vector<uint32_t> unpictured() const;

  // What a screenshot is of: the window, unless it is of the screen or a selection; the output, and
  // the size it had when a selection was drawn on it; and the part of the output shown and how.
  struct Aim {
    ::ScreenshotSubject subject;
    uint32_t window = 0;
    uint32_t output = 0;
    desktop::compositor::Output size;
    Rectangle area;
    Scene::Still still;
  };

  // Brings `aim` up to date with what is there now. Says why there can be no picture of it, or
  // kSuccess.
  desktop::SystemCallError take(Aim &aim);

  // Draws what `aim` says into new memory charged to `payer`, in the space the output prefers, so
  // night light does not warm it, and answers `context` with it. Frames go on being drawn while the
  // memory is made and the GPU works, so the picture is of the moment between the two.
  desktop::base::Task takePicture(desktop::rpc::Compositor::ScreenshotContext context, Payer payer,
                                  Aim aim);

  // The window whose menu the last press took focus from, or zero, so Compositor.currentMenu from
  // the panel control pressed closes the menu rather than opening it again.
  uint32_t menuDismissed_ = 0;

  // The workspaces as kept under /User, once keepWorkspaces() starts it. Declared after them, so it
  // is destroyed first.
  std::unique_ptr<desktop::compositor::WorkspaceFile> file_;

  // The installed programs' launcher entries, which give a window's frame its program's icon, the
  // icon sets they name, opened as they are first needed, and each program's icon once looked up.
  desktop::applications::Catalog catalog_;
  std::unique_ptr<desktop::applications::Watcher> catalogWatcher_;
  std::map<std::string, std::unique_ptr<desktop::drawing::Icons>> iconSets_;
  std::map<std::string, std::shared_ptr<const desktop::drawing::Icon>> icons_;

  // A program's own icon, or null for the generic one.
  std::shared_ptr<const desktop::drawing::Icon> iconFor(const std::string &application);

  // The title `entry`'s caption shows: the window's own, or the one before it until the fonts its
  // own needs are loaded, which this starts. Finding a font for a character the caption font lacks
  // and reading it would otherwise hold up every frame.
  const std::string &captionTitle(Entry &entry);

  // Loads the caption font, then the fonts of the titles no caption shows yet, until every caption
  // shows its window's.
  desktop::base::Task loadTitles();

  // The arrangement may have changed, so the file may need saving.
  void arranged() {
    if (file_) {
      file_->changed();
    }
  }

  // Answers the workspace waits that are behind, and saves the workspaces a second later.
  void answerWorkspaces();

  // Puts back the workspaces read from the file, or null for none, with the windows they held
  // asleep and those already open placed again in the one shown.
  void restoreWorkspaces(const desktop::settings::Value *saved);

  // The window to focus in a workspace being shown: the one focused when it was left if it is still
  // there, else the floating window on top, else the newest stack's. Zero for an empty workspace.
  uint32_t focusIn(desktop::compositor::Workspace &workspace);

  // The window a window is a dialog of, and so on up, or the window itself if it is not a dialog.
  uint32_t rootOf(uint32_t window);

  // The frame state currently drawn, compared against the Seat's so a pointer report that crosses
  // no button redraws no caption.
  desktop::compositor::Pointing drawn_;

  // An output the screen composes onto: its channel and framebuffer, the backend and Scene that
  // draw it, its passes and their pacing, its cursor plane and whether it is blanked. Kept for as
  // long as the compositor runs once its display has been seen, as the driver keeps its
  // framebuffer, and dark while its display is away. See services/displays.md.
  struct Output {
    // Which of the display's outputs it is, and the channel to it, which `display` points at. The
    // first output's channel is main's.
    uint32_t identifier = 0;
    std::unique_ptr<desktop::base::rpc::Client> transport;
    std::unique_ptr<desktop::rpc::Output::Client> client;
    desktop::rpc::Output::Client *display = nullptr;

    // Whether it is lit and composed onto. The first output always is, keeping its size while its
    // display is away.
    bool active = false;

    // Where its top left corner is in the pixels of the space every output shares, which the seat
    // keeps the cursor within: the first's at the origin. See arrangeOutputs().
    uint32_t x = 0;
    uint32_t y = 0;

    // How many of its pixels make a logical unit, in 120ths, which its windows are configured with
    // and its frames drawn at, and the caption face at that size. See Screen::toShared.
    uint32_t scale = desktop::compositor::kUnitScale;
    std::unique_ptr<desktop::drawing::Text> title;

    // The display's framebuffer, sized for its largest mode rather than the current one. Mapped
    // once; a resize moves the mode within this memory.
    desktop::base::Pageset frame;
    desktop::base::Vmar mapping;
    uint32_t *pixels = nullptr;
    size_t extent = 0;

    // Composition on the GPU, where the outputs compose there. Kept after it stops presenting,
    // until another replaces it, and shared with watchPresents, which awaits it. Declared before
    // the scene, which holds its device's images, so it is destroyed after it.
    std::shared_ptr<desktop::compositor::GpuBackend> gpu;

    // When to try the GPU again after leaving it, and whether returnToGpu is waiting to.
    desktop::compositor::Recovery recovery;
    bool returning = false;

    // Mirrors whose buffers have changed since they were copied; see refreshMirrors.
    std::vector<std::weak_ptr<desktop::compositor::Mirror>> mirrors;

    // From asking the display to blank until an unblank is answered. A GPU pass draws nothing
    // meanwhile, since presenting to a dark display fails.
    bool dark = false;

    // The buffer the latest present showed as it is, if it did; see scanout(). The window whose it
    // is, while the screen shows a window's buffer, and the last window that was logged.
    std::weak_ptr<desktop::compositor::Scanout> onScreen;
    // The first pass after a workspace snapshot that may still be copying window buffers, until
    // that pass reaches the screen, or zero.
    uint64_t snapshotPass = 0;
    uint32_t scanning = 0;
    uint32_t scanLogged = 0;
    uint32_t refusalLogged = 0;

    // The current mode's rows within the framebuffer, and the surface the Scene draws into over
    // them.
    uint32_t stride = 0;
    sk_sp<SkSurface> surface;
    uint32_t generation = 0;

    // The wallpaper the scene shows or is being given, so that a resize or restyle changing none
    // of it decodes nothing; and whether one is being composed (composeWallpaper).
    std::optional<WantedWallpaper> wallpaper;
    bool composingWallpaper = false;

    // The display it shows, as Workspaces knows it: its EDID's identity, with the connector's name
    // where that gives no serial number (see identityOf()), the connector's name, and whether the
    // display is part of the machine, as a laptop's panel is.
    std::string identity;
    std::string connector;
    bool builtIn = false;
    // Where the camera in its display is, in its pixels, from the first row down; empty for none.
    Rectangle camera;
    // The name its EDID gives the display, such as "DELL U2515H", or empty.
    std::string name;
    // What its EDID says of its colors, where it gave an EDID, whether it is a window on a host,
    // and what it is taken to show (colorFor). How it is lit in HDR, if it is, and whether it is
    // being lit in HDR or out of it, while nothing is drawn (light). Whether its display engine
    // converts what it shows (Output.setColor), and what the conversion it was last given is for.
    std::optional<desktop::display::EdidColor> edidColor;
    bool emulated = false;
    desktop::display::color::Characterization color;
    std::optional<Hdr> hdr;
    bool relighting = false;
    bool colorTransform = false;
    std::optional<Conversion> colorSent;
    // The panel's HDR: how far its backlight has risen; whether the output composes in the range
    // with room for it, the first pass that did until it is on the screen, and whether it is about
    // to change; whether an HDR window was on it when last looked; whether the engine or swapchain
    // refused; and moveHeadroom's timer, whether it runs and whether it has to look again.
    desktop::compositor::PanelHeadroom headroom;
    bool extended = false;
    uint64_t extendedPass = 0;
    bool switching = false;
    bool bright = false;
    bool headroomRefused = false;
    bool movingHeadroom = false;
    bool headroomDue = false;
    desktop::base::Timer headroomTimer;
    // The space the CPU surface composes in (compositionSpaceOf).
    sk_sp<SkColorSpace> composing;
    // The picture's size its EDID gives, zero where none is known (sizeOf), which gives its scale
    // with the mode (scaleFor); the modes it offers, preferred first, and the one it is lit at, as
    // Display.outputs last listed them.
    uint32_t widthMillimeters = 0;
    uint32_t heightMillimeters = 0;
    std::vector<desktop::compositor::DisplayMode> modes;
    desktop::compositor::DisplayMode mode;
    // A mode chosen for its display that the display engine would not light it at, which is not
    // tried again until the choice changes.
    std::optional<desktop::compositor::DisplayMode> refused;

    // When it went dark, or zero while lit, whether its workspace shown held the focus then, and
    // the timer that ends kDarkHold. See holdDark().
    uint64_t darkSince = 0;
    bool heldFocus = false;
    desktop::base::Timer holdTimer;

    // The cursor the display draws, where it can, and whether sendCursor is running.
    desktop::compositor::CursorPlane cursorPlane;
    bool cursorSending = false;

    Scene scene;
    bool presenting = false;

    // The last kPassesKept passes, oldest first.
    std::deque<Pass> passes;
    uint64_t nextPass = 1;

    std::vector<Redraw> redrawing;
    std::deque<Queued> presentsQueued;

    // A GPU pass found every image shown or queued, and the next present to be shown wakes one.
    bool awaitingImage = false;

    // What the GPU last took to draw a pass, for one whose time has not arrived yet.
    uint64_t lastGpu = 0;

    // When GPU passes start, from when presents were shown and what passes cost. While paced,
    // paceTo is waiting for one on paceTimer. plan is the refresh the next pass aims for, or
    // nothing for a pass that was not paced.
    desktop::compositor::Pacing pacing;
    desktop::compositor::Pacing::Plan plan;
    bool paced = false;

    // When the timer that let a commit whose time had come into the scene was set for, until a pass
    // starts, or zero.
    uint64_t due = 0;
    desktop::base::Timer paceTimer;

    // The display is to blank once the queued presents are shown, since presenting to a dark
    // display fails, and, for an output besides the first, whether it was last told to blank.
    bool blankWhenShown = false;
    bool blanked = false;
    bool blankable = true;
    bool blanking = false;
  };
};

Screen::Screen(desktop::base::Executor &executor, desktop::base::Worker &files, uint32_t scale,
               desktop::ui::Appearance appearance)
    : executor_(executor), files_(files), scale_(scale), appearance_(std::move(appearance)) {
  outputs_.push_back(std::make_unique<Output>());
  out().active = true;
  out().scale = scale_;
}

Screen::Output *Screen::outputFor(uint32_t identifier) {
  for (auto &output : outputs_) {
    if (output->identifier == identifier) {
      return output.get();
    }
  }
  return nullptr;
}

uint32_t Screen::keyOf(const Output &output) const {
  auto found =
      std::ranges::find_if(outputs_, [&output](const auto &each) { return each.get() == &output; });
  return static_cast<uint32_t>(found - outputs_.begin());
}

bool Screen::isPanel(uint32_t window) const {
  return window && std::ranges::any_of(windows_, [window](const Entry &entry) {
           return entry.panelOutput && entry.service->identifier() == window;
         });
}

uint32_t Screen::panelOn(uint32_t key) const {
  if (key >= outputs_.size()) {
    return 0;
  }
  auto identifier = outputAt(key).identifier;
  for (const auto &entry : windows_) {
    if (entry.panelOutput == identifier && !entry.gone()) {
      return entry.service->identifier();
    }
  }
  return 0;
}

bool Screen::anyPanel() const {
  return std::ranges::any_of(windows_,
                             [](const Entry &entry) { return entry.panelOutput.has_value(); });
}

uint32_t Screen::outputOf(uint32_t window) {
  // Bounded by the number of windows, as rootOf is, since an owner is followed to its own.
  for (size_t steps = 0; steps <= windows_.size(); ++steps) {
    if (const auto *workspace = workspaces_.holding(window)) {
      return workspace->output;
    }
    const auto *entry = entryFor(window);
    if (entry == nullptr) {
      return primaryKey();
    }
    if (entry->panelOutput) {
      auto *output = outputFor(*entry->panelOutput);
      return output ? keyOf(*output) : primaryKey();
    }
    if (entry->popupOwner) {
      window = entry->popupOwner;
    } else if (entry->hud && entry->hudRequest.place == desktop::compositor::HudPlace::kOver) {
      window = entry->hudRequest.over;
    } else if (entry->dragIcon) {
      return outputUnder(seat_.x(), seat_.y());
    } else {
      return workspaces_.shownOn(entry->output) ? entry->output : primaryKey();
    }
  }
  return primaryKey();
}

uint32_t Screen::outputUnder(int32_t x, int32_t y) const {
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    const auto &output = outputAt(key);
    if (!inUse(key)) {
      continue;
    }
    auto area = sharedArea(output);
    if ((x >= int64_t{area.x}) && (x < int64_t{area.x} + area.width) && (y >= int64_t{area.y}) &&
        (y < int64_t{area.y} + area.height)) {
      return key;
    }
  }
  return workspaces_.current();
}

bool Screen::inUse(uint32_t key) const {
  const auto &output = outputAt(key);
  return output.active && output.surface && !(output.builtIn && lidAway_);
}

uint32_t Screen::cameraRowsOn(const Output &output) {
  return desktop::compositor::logicalCovering(output.camera.height, output.scale);
}

uint32_t Screen::panelHeightOn(const Output &output) const {
  return std::min(std::max(panelHeight_, cameraRowsOn(output)),
                  desktop::compositor::logicalFor(output.scene.output().height, output.scale));
}

uint32_t Screen::reservedOn(uint32_t key) const {
  const auto &output = outputAt(key);
  return panelOn(key) ? panelHeightOn(output) : cameraRowsOn(output);
}

Rectangle Screen::logicalArea(uint32_t key) const {
  using desktop::compositor::logicalFor;
  const auto &output = outputAt(key);
  return {static_cast<int32_t>(logicalFor(output.x, scale_)),
          static_cast<int32_t>(logicalFor(output.y, scale_)),
          logicalFor(output.scene.output().width, output.scale),
          logicalFor(output.scene.output().height, output.scale)};
}

Rectangle Screen::clearArea(uint32_t key) const {
  auto area = logicalArea(key);
  auto rows = std::min(cameraRowsOn(outputAt(key)), area.height);
  area.y += static_cast<int32_t>(rows);
  area.height -= rows;
  return area;
}

// Rounded toward negative infinity, so a rectangle's edges keep their order on either side of zero.
int32_t Screen::toShared(const Output &output, int32_t own) const {
  auto product = int64_t{own} * scale_;
  auto divisor = int64_t{output.scale};
  return static_cast<int32_t>((product >= 0 ? product : product - divisor + 1) / divisor);
}

int32_t Screen::toOwn(const Output &output, int32_t shared) const {
  auto product = int64_t{shared} * output.scale;
  auto divisor = int64_t{scale_};
  return static_cast<int32_t>((product >= 0 ? product : product - divisor + 1) / divisor);
}

Rectangle Screen::toShared(const Output &output, const Rectangle &own) const {
  auto left = toShared(output, own.x);
  auto top = toShared(output, own.y);
  auto right = toShared(output, own.right());
  auto bottom = toShared(output, own.bottom());
  return {static_cast<int32_t>(output.x) + left, static_cast<int32_t>(output.y) + top,
          static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top)};
}

Rectangle Screen::toOwn(const Output &output, const Rectangle &shared) const {
  auto left = toOwn(output, shared.x - static_cast<int32_t>(output.x));
  auto top = toOwn(output, shared.y - static_cast<int32_t>(output.y));
  auto right = toOwn(output, shared.right() - static_cast<int32_t>(output.x));
  auto bottom = toOwn(output, shared.bottom() - static_cast<int32_t>(output.y));
  return {left, top, static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top)};
}

Rectangle Screen::overlayArea(const Output &output, const Rectangle &logical) const {
  using desktop::compositor::pixelsAt;
  using desktop::compositor::pixelsFor;
  auto own = toOwn(output, {pixelsAt(logical.x, scale_), pixelsAt(logical.y, scale_), 0, 0});
  return {own.x, own.y, pixelsFor(logical.width, output.scale),
          pixelsFor(logical.height, output.scale)};
}

Rectangle Screen::sharedArea(const Output &output) const {
  const auto &size = output.scene.output();
  return toShared(output, Rectangle{0, 0, size.width, size.height});
}

Rectangle Screen::touchArea() const {
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    if (outputAt(key).builtIn) {
      return inUse(key) ? sharedArea(outputAt(key)) : Rectangle{};
    }
  }
  if ((primaryKey() < outputs_.size()) && inUse(primaryKey())) {
    return sharedArea(outputAt(primaryKey()));
  }
  return {};
}

int32_t Screen::workspaceX(uint32_t key, int32_t x) const {
  return logicalPoint(x - static_cast<int32_t>(outputAt(key).x), scale_);
}

int32_t Screen::workspaceY(uint32_t key, int32_t y) const {
  return logicalPoint(y - static_cast<int32_t>(outputAt(key).y), scale_) -
         static_cast<int32_t>(reservedOn(key));
}

void Screen::keepPinnedCopies() {
  pins_ = std::make_unique<desktop::compositor::ClipboardPins>(
      executor_, files_, [this](std::vector<desktop::compositor::PinnedCopy> copies) {
        executor_.spawn(restorePinned(std::move(copies)));
      });
}

desktop::base::Task Screen::restorePinned(std::vector<desktop::compositor::PinnedCopy> copies) {
  auto turn = co_await pinning_.lock();
  for (auto &copy : copies) {
    desktop::compositor::ClipboardHistory<desktop::compositor::Clip>::Entry entry;
    entry.bytes = copy.bytes();
    entry.program = copy.program;
    entry.copied = copy.copied;
    entry.summary = copy.summary;
    if (auto id = history_.restorePinned(std::move(entry))) {
      pinned_[id] = std::move(copy);
    }
  }
  answerClipboardHistory();

  // Pinned before /User was there: kept now.
  std::vector<uint64_t> unkept;
  for (const auto &entry : history_.entries()) {
    if (entry.pinned && !pinned_.contains(entry.id)) {
      unkept.push_back(entry.id);
    }
  }
  for (auto id : unkept) {
    (void)co_await keepPinned(id);
  }
  (void)co_await savePinned();
}

desktop::base::Async<bool> Screen::savePinned() {
  if (!pins_) {
    co_return false;
  }
  std::vector<desktop::compositor::PinnedCopy> copies;
  for (const auto &entry : history_.entries()) {
    if (auto found = pinned_.find(entry.id); entry.pinned && found != pinned_.end()) {
      copies.push_back(found->second);
    }
  }
  co_return co_await pins_->save(std::move(copies));
}

desktop::base::Async<bool> Screen::keepPinned(uint64_t id) {
  const auto *entry = history_.find(id);
  if (!pins_ || !pins_->loaded() || !entry || !entry->data) {
    co_return false;
  }
  desktop::compositor::PinnedCopy copy;
  for (const auto &format : entry->data->formats()) {
    copy.formats.emplace_back(format.name, format.size);
  }
  copy.summary = entry->summary;
  copy.program = entry->program;
  copy.copied = entry->copied;
  copy.file = co_await pins_->write(entry->data);
  if (copy.file.empty()) {
    co_return false;
  }
  pinned_[id] = std::move(copy);
  co_return true;
}

desktop::base::Async<bool> Screen::forgetPinned(uint64_t id) {
  auto found = pinned_.find(id);
  if (found == pinned_.end()) {
    co_return false;
  }
  auto file = std::move(found->second.file);
  pinned_.erase(found);
  if (!pins_) {
    co_return false;
  }
  co_return co_await pins_->remove(std::move(file));
}

desktop::base::Async<bool> Screen::mayOfferAgain(uint64_t id) {
  const auto *entry = history_.find(id);
  auto clip = entry ? entry->data : nullptr;
  const auto *files = clip ? clip->find(desktop::window::kClipboardFiles) : nullptr;
  if (!files) {
    co_return true;
  }
  auto session = entry->session;
  auto list = [clip, files] {
    std::string data;
    return clip->read(*files, data) ? desktop::window::parseClipboardFiles(data) : std::nullopt;
  };
  auto listed = clip->large() ? co_await clips_.run(list) : list();
  if (!listed || !session) {
    co_return false;
  }
  co_return co_await sessionOffers(session, std::move(listed->paths), listed->cut) ==
      desktop::SystemCallError::kSuccess;
}

void Screen::keepWorkspaces() {
  file_ = std::make_unique<desktop::compositor::WorkspaceFile>(
      executor_, files_,
      [this] {
        auto saved = workspaces_.save([this](uint32_t window) { return sleeperOf(window); });
        if (settling_) {
          saved.set("settling", desktop::settings::Value(true));
        }
        return saved;
      },
      [this](const desktop::settings::Value *saved) { restoreWorkspaces(saved); });
}

void Screen::followApplications() {
  catalogWatcher_ = std::make_unique<desktop::applications::Watcher>(executor_, catalog_, [this] {
    // A bundle came, went or changed: its icons are read again, and every window's looked up.
    iconSets_.clear();
    icons_.clear();
    for (auto &entry : windows_) {
      entry.icon = iconFor(entry.application);
    }
    redecorate();
    wake();
  });
  for (auto &entry : windows_) {
    entry.icon = iconFor(entry.application);
  }
  redecorate();
}

std::string Screen::applicationFor(const std::string &program, const std::string &entry) {
  if (entry.empty() || !catalogWatcher_) {
    return program;
  }
  auto identity = desktop::applications::entryIdentity(program, entry);
  const auto *found = catalog_.forProgram(identity);
  return (found && (found->kept == entry)) ? identity : program;
}

std::string Screen::placedAs(const std::string &program, std::string_view entry) {
  auto named = !entry.empty() && (entry.size() <= kMostPlacedAs) && desktop::text::valid(entry);
  return named ? desktop::applications::entryIdentity(program, entry) : program;
}

std::shared_ptr<const desktop::drawing::Icon> Screen::iconFor(const std::string &application) {
  if (application.empty() || !catalogWatcher_) {
    return nullptr;
  }
  if (auto found = icons_.find(application); found != icons_.end()) {
    return found->second;
  }
  std::shared_ptr<const desktop::drawing::Icon> icon;
  if (const auto *entry = catalog_.forProgram(application)) {
    auto source = catalog_.iconOf(*entry);
    if (!source.set.empty()) {
      auto set = iconSets_.find(source.set);
      if (set == iconSets_.end()) {
        // A bundle need not have a set of its own, which is not worth a logged failure.
        struct stat about{};
        std::unique_ptr<desktop::drawing::Icons> opened;
        if (::stat(source.set.c_str(), &about) == 0) {
          opened = desktop::drawing::Icons::openPath(source.set);
        }
        set = iconSets_.emplace(source.set, std::move(opened)).first;
      }
      if (set->second) {
        if (auto found = set->second->find(source.name)) {
          icon = std::make_shared<const desktop::drawing::Icon>(std::move(*found));
        }
      }
    }
  }
  icons_.emplace(application, icon);
  return icon;
}

// Clamps a client's logical rectangle to output `key`, in the logical units every output shares:
// moved first, and shrunk only if it still does not fit. Moving keeps a menu at the size its
// content was laid out for; shrinking is only for a screen smaller than the menu.
Rectangle Screen::hold(uint32_t key, int32_t x, int32_t y, uint32_t width, uint32_t height) const {
  auto screen = clearArea(key);
  width = std::min(width, screen.width);
  height = std::min(height, screen.height);

  auto left = std::max<int64_t>(x, screen.x);
  auto top = std::max<int64_t>(y, screen.y);
  left = std::min<int64_t>(left, int64_t{screen.right()} - width);
  top = std::min<int64_t>(top, int64_t{screen.bottom()} - height);
  return {static_cast<int32_t>(left), static_cast<int32_t>(top), width, height};
}

bool Screen::reposition(uint32_t identifier, int32_t &x, int32_t &y, uint32_t &width,
                        uint32_t &height) {
  auto found =
      std::find_if(overlays_.begin(), overlays_.end(),
                   [identifier](const Overlay &overlay) { return overlay.window == identifier; });
  if (found == overlays_.end()) {
    return false;
  }

  found->area = hold(outputOf(identifier), x, y, width, height);
  x = static_cast<int32_t>(found->area.x);
  y = static_cast<int32_t>(found->area.y);
  width = found->area.width;
  height = found->area.height;

  arrange();
  wake();
  return true;
}

Screen::~Screen() = default;

desktop::ChannelHandle Screen::createWindow(std::string title, ::WindowRole role,
                                            std::string application, uint64_t session, Payer payer,
                                            uint32_t parent, uint32_t popupOwner, Rectangle popup,
                                            bool tooltip, ::Presentation presentation,
                                            const Hud *hud, bool menu, bool dragIcon, bool modeless,
                                            uint32_t panelOutput, uint32_t placement,
                                            const WindowOpener &opener, const std::string &placedAs,
                                            uint32_t waking) {
  auto panel = role == ::WindowRole::PANEL;
  auto lock = role == ::WindowRole::LOCK;
  auto trusted = role == ::WindowRole::TRUSTED || lock;
  // A trusted window is outside the layout as an overlay is, with no dialogs, popups or capture.
  auto overlay = role == ::WindowRole::OVERLAY || trusted;

  auto taken = std::ranges::any_of(
      windows_, [panelOutput](const Entry &entry) { return entry.panelOutput == panelOutput; });
  if ((panel && taken) || (trusted && !lock && trusted_) || (lock && lockWindow_)) {
    return {};
  }

  // Nothing is dragged or selected while the system asks the person something.
  if (trusted) {
    cancelDrag();
    cancelSelecting();
  }

  // Bounded so a client cannot fill the screen with overlays. A menu with a few submenus beside the
  // desktop's own surfaces is the most anything needs, and the limit is generous.
  if (overlay && !trusted && (overlays_.size() >= kMaximumOverlays)) {
    return {};
  }

  desktop::base::ChannelPair pair;

  try {
    pair = desktop::base::ChannelRef::create();
  } catch (const std::exception &thrown) {
    desktop::base::logWarning("Could not make a channel for a window: %s.", thrown.what());
    return {};
  }

  auto identifier = waking ? waking : nextWindow_++;
  auto channelId = pair.first.id();
  WindowService::Reposition placer;
  if (overlay && !popupOwner && !hud && !trusted && !dragIcon) {
    placer = [this, identifier](int32_t &x, int32_t &y, uint32_t &width, uint32_t &height) {
      return reposition(identifier, x, y, width, height);
    };
  }

  // Only a window with a frame has a floating size, and an overlay has no dialogs: a menu's choices
  // are made in the menu.
  WindowService::Popup popper;
  WindowService::Dialog dialog;
  WindowService::Resize resize;
  WindowService::Capture capture;
  WindowService::Capture keyboard;
  if (!overlay || (popupOwner && !tooltip)) {
    popper = [this, identifier, application, session,
              payer](int32_t &x, int32_t &y, uint32_t aw, uint32_t ah, uint32_t &width,
                     uint32_t &height, bool tooltip, ::PopupPlacement placement,
                     desktop::SystemCallError &error) {
      return openPopup(identifier, application, session, payer, x, y, aw, ah, width, height,
                       tooltip, placement, error);
    };
  }
  if (!overlay) {
    dialog = [this, identifier, application, session, payer](std::string title, bool modeless,
                                                             desktop::SystemCallError &error) {
      reap();
      error = desktop::SystemCallError::kNoMemory;
      // Its opener is its parent's, which createWindow takes from the parent.
      return createWindow(std::move(title), ::WindowRole::TILED, application, session, payer,
                          identifier, 0, {}, false, ::Presentation::NORMAL, nullptr, false, false,
                          modeless);
    };
  }
  if (hud) {
    resize = [this, identifier](uint32_t &width, uint32_t &height) {
      return resizeHud(identifier, width, height);
    };
  }
  if (menu) {
    resize = [this, identifier](uint32_t &width, uint32_t &height) {
      return resizeMenu(identifier, width, height);
    };
  }
  if (trusted) {
    resize = [this, identifier](uint32_t &width, uint32_t &height) {
      return resizeTrusted(identifier, width, height);
    };
  }
  if (!overlay && !panel) {
    capture = [this, identifier](bool enabled) { return capturePointer(identifier, enabled); };
    keyboard = [this, identifier](bool enabled) { return captureKeyboard(identifier, enabled); };
    resize = [this, identifier](uint32_t &width, uint32_t &height) {
      return resizeFloating(identifier, width, height);
    };
  }

  auto service = std::make_unique<WindowService>(
      executor_, waking ? sceneOf(waking) : out().scene, *this, [this] { wake(); }, identifier,
      std::move(title), std::move(placer),
      [this, identifier](std::string_view name) { return chooseCursor(identifier, name); },
      std::move(dialog), std::move(resize), std::move(capture), std::move(popper), this,
      [this] { redecorate(); }, std::move(keyboard),
      [this, identifier](std::shared_ptr<const Scene::Picture> picture) {
        return pictureCursor(identifier, std::move(picture));
      },
      [this, identifier](desktop::SystemCallError &error) {
        return connectWindow(identifier, error);
      });
  if (panel) {
    service->setHud([this, application, session, payer](uint32_t &width, uint32_t &height,
                                                        ::HudPlacement placement, bool interactive,
                                                        uint32_t over, int32_t &x, int32_t &y,
                                                        desktop::SystemCallError &error) {
      return openHud(application, session, payer, width, height, placement, interactive, over, x, y,
                     error);
    });
    service->setTargets(
        [this, identifier](std::vector<desktop::compositor::WorkspaceTarget> targets) {
          if (auto *entry = entryFor(identifier)) {
            entry->targets = std::move(targets);
          }
        });
  }
  // A modeless dialog may show what it shows over the whole display, as a preview does.
  if (!overlay && !panel && (!parent || modeless)) {
    service->allowFullscreen(
        [this, identifier](bool enabled, bool &fullscreen, desktop::SystemCallError &error) {
          return requestFullscreen(identifier, enabled, fullscreen, error);
        });
  }
  if (hud && hud->toast()) {
    service->allowActivate([this, identifier] { return activateToast(identifier); });
  }
  if (!overlay && !panel && !parent) {
    service->allowActivate([this, identifier, session] { return activate(identifier, session); });
    service->allowPlace([this, identifier, session](uint32_t placement) {
      return placeWindow(identifier, session, placement);
    });
    service->allowStatus([this, identifier](desktop::window::Status status) {
      return setStatus(identifier, std::move(status));
    });
    service->allowRestore(
        [this, identifier](desktop::window::Restore restore, bool &kept) {
          return setRestore(identifier, std::move(restore), kept);
        },
        [this, identifier] { return asleepWith(identifier); });
  }
  if (!overlay) {
    service->setMenu([this, identifier, application, session,
                      payer](uint32_t &width, uint32_t &height, int32_t &x, int32_t &y,
                             desktop::SystemCallError &error) {
      return openMenu(identifier, application, session, payer, width, height, x, y, error);
    });
  }
  // Window.popup's popups move, hide and show themselves; a menu follows the compositor's rule.
  if (popupOwner && !menu) {
    service->allowPopupControl(
        [this, identifier](int32_t &x, int32_t &y, uint32_t aw, uint32_t ah, uint32_t &width,
                           uint32_t &height, ::PopupPlacement placement,
                           desktop::SystemCallError &error) {
          return placePopup(identifier, {x, y, aw, ah, width, height, placement}, x, y, width,
                            height, error);
        },
        [this, identifier](bool shown, int32_t &x, int32_t &y, uint32_t &width, uint32_t &height,
                           desktop::SystemCallError &error) {
          return showPopup(identifier, shown, x, y, width, height, error);
        });
  }
  service->setClipboardGate([this, identifier] { return focusedProgram(identifier); });
  service->setTimed([this] { releaseTimed(); });
  service->setRefreshed([this, identifier] { return refreshOf(identifier); });
  service->setFileCheck([this, identifier](std::vector<std::string> paths, bool write) {
    return offers(identifier, std::move(paths), write);
  });
  service->allowEmbedding(
      [this, identifier, payer](uint32_t &surface, desktop::SystemCallError &error) {
        return embedSurface(identifier, payer, surface, error);
      },
      [this, identifier](uint32_t surface, Rectangle area) {
        placeSurface(identifier, surface, area);
      });

  // The trusted window's questions are the person's alone to answer, and a tooltip and a drag's
  // icon take no input.
  if (!trusted && !tooltip && !dragIcon) {
    service->allowAutomation([this] { wake(); });
  }

  // Any window that can hold a press can drag; a drag's icon takes none.
  if (!dragIcon) {
    service->allowDrag(
        [this, identifier, application, session,
         payer](std::shared_ptr<const desktop::compositor::Clip> items,
                std::vector<desktop::window::DragFile> files, uint8_t actions, uint32_t width,
                uint32_t height, uint32_t hotspotX, uint32_t hotspotY, bool carries,
                desktop::ChannelHandle &icon, desktop::SystemCallError &error) {
          return startDrag(identifier, application, session, payer, std::move(items),
                           std::move(files), actions, width, height, hotspotX, hotspotY, carries,
                           icon, error);
        },
        [this, identifier](uint8_t action, desktop::SystemCallError &error) {
          return acceptDrag(identifier, action, error);
        },
        [this, identifier] { return droppedOnceGiven(identifier); },
        [this, identifier] { cancelDrag(identifier); });
  }
  service->setPayer(std::move(payer));
  auto server =
      std::make_unique<desktop::rpc::Window::Server>(executor_, std::move(pair.first), *service);

  // An exited client draws no frames and moves no pointer, so nothing else would trigger a pass.
  // Reaping happens in the pass that wake() starts, not in this callback, because the server is
  // still running when it calls back.
  server->onEnded([](void *screen) { static_cast<Screen *>(screen)->wake(); }, this);
  server->start();

  if (auto *asleep = waking ? entryFor(waking) : nullptr) {
    Entry woken{std::move(service), std::move(server)};
    woken.application = application;
    woken.session = session;
    woken.channel = channelId;
    woken.launchers = opener.launchers;
    woken.desktop = opener.desktop;
    woken.interrupts = opener.interrupts;
    woken.kept = opener.kept;
    wakeAsleep(*asleep, std::move(woken));
    return pair.second.release();
  }

  // Who had focus before an interactive HUD surface takes it, which is read before focus() below.
  auto previousFocus = seat_.focus();
  windows_.push_back(Entry{std::move(service), std::move(server)});
  windows_.back().tooltip = tooltip;
  windows_.back().dragIcon = dragIcon;
  if (dragIcon) {
    dragIcon_ = identifier;
  }
  windows_.back().application = application;
  windows_.back().session = session;
  windows_.back().channel = channelId;
  windows_.back().launchers = opener.launchers;
  windows_.back().desktop = opener.desktop;
  windows_.back().interrupts = opener.interrupts;
  windows_.back().kept = opener.kept;
  // A window opened through a dialog taken over is drawn by the program that took it, and one
  // opened through any window has that window's opener.
  if (auto from = parent ? parent : popupOwner) {
    if (const auto *through = entryFor(from)) {
      auto launchers = through->launchers;
      auto fromDesktop = through->desktop;
      if (through->drawerSession) {
        auto taken = through->drawer;
        auto takenSession = through->drawerSession;
        windows_.back().drawer = std::move(taken);
        windows_.back().drawerSession = takenSession;
      }
      windows_.back().launchers = std::move(launchers);
      windows_.back().desktop = fromDesktop;
    }
  }

  // Focus follows placement. Passive tooltips stay outside the seat; other new windows receive
  // typing without being clicked, except a notification, which appears unasked and so takes focus
  // only when pressed, a modeless dialog, which never takes it, and a panel, which takes it only
  // when nothing has it, as the desktop starts: one opened for a display plugged in later leaves
  // typing where it was. While the session is locked the lock window alone takes it, and only
  // then. Of the rest, only a window of a program a person is using takes it
  // (Activations::takesFocus), so a program cannot open one to take the keyboard and the clipboard
  // from whatever the person is using: the trusted window, the desktop's HUD surfaces and a popup,
  // whose owner has the focus, always do. Decided before it is placed, since a stack shows a tab
  // added to it, and passes the focus it had to it.
  auto focusable =
      !tooltip && !modeless &&
      !(hud && (hud->place == desktop::compositor::HudPlace::kNotification || hud->toast())) &&
      !(panel && previousFocus) && (locked_ == lock);
  auto tabOf = activations_.tabOf(session, monotonicNow());
  auto behind = focusable && !(trusted || hud || popupOwner) && !takesFocus(identifier);
  windows_.back().icon = iconFor(application);
  windows_.back().output = workspaces_.current();
  if (hud) {
    windows_.back().hud = true;
    windows_.back().hudRequest = *hud;
    windows_.back().returnFocus = tooltip ? 0 : previousFocus;
  }
  if (trusted) {
    windows_.back().trusted = true;
    windows_.back().returnFocus = previousFocus;
    if (lock) {
      windows_.back().lock = true;
      lockWindow_ = identifier;
    } else {
      trusted_ = identifier;
    }
  }
  if (popupOwner) {
    auto &entry = windows_.back();
    entry.popupOwner = popupOwner;
    const auto *owner = entryFor(popupOwner);
    entry.popupRoot = owner->popupRoot ? owner->popupRoot : popupOwner;
    entry.popupOwnerContent = owner->content;
    entry.popupScale = outputAt(owner->placedOn).scale;
    // Its size before the arrangement below places it; openMenu then records the size asked for.
    entry.menu = menu;
    entry.menuWidth = popup.width;
    entry.menuHeight = popup.height;
  }
  if (parent) {
    // A dialog starts at a small size centered over its parent, which setSize changes once its
    // client has measured its content. A dialog of the panel is centered over the screen.
    // It joins its parent's workspace, shown or not; the panel's joins the one its output shows.
    windows_.back().parent = parent;
    windows_.back().modeless = modeless;
    windows_.back().beside = modeless;
    auto *home = workspaces_.shownOn(primaryKey());
    Rectangle over{0, 0, home->layout.width(), home->layout.height()};
    if (auto *holding = workspaces_.holding(parent)) {
      home = holding;
      over = holding->areaOf(parent);
    }
    auto width = std::min(kDialogStartWidth, over.width);
    auto height = std::min(kDialogStartHeight, over.height);
    home->floating.add(identifier,
                       {over.x + static_cast<int32_t>((over.width - width) / 2),
                        over.y + static_cast<int32_t>((over.height - height) / 2), width, height});
  } else if (panel) {
    windows_.back().panelOutput = panelOutput;
  } else if (trusted) {
    overlays_.push_back(Overlay{
        identifier, trustedArea(kDialogStartWidth, kDialogStartHeight, windows_.back().output)});
  } else if (overlay) {
    // Outside the layout, so it takes no space from other windows. Owned popups start at their
    // granted placement. Independent overlays start small at the top left until setGeometry.
    overlays_.push_back(
        Overlay{identifier, (popupOwner || hud || dragIcon)
                                ? popup
                                : Rectangle{0, 0, kOverlayStartExtent, kOverlayStartExtent}});
  } else {
    // Where one of its application's windows was, or beside the only stack shown, or a tab of the
    // stack being typed at, or floating in the middle when it asks to. Always in the workspace
    // shown, which is where it is being typed.
    auto width = layout().width();
    auto height = layout().height();
    using desktop::compositor::Frame;
    Rectangle middle{static_cast<int32_t>(width / 4), static_cast<int32_t>(height / 4),
                     std::max(width / 2, Frame::kMinimumWidth),
                     std::max(height / 2, Frame::kMinimumHeight)};
    using Request = desktop::compositor::Workspaces::Request;
    auto request = presentation == ::Presentation::FULLSCREEN ? Request::kFullscreen
                   : presentation == ::Presentation::FLOATING ? Request::kFloating
                   : (tabOf && !behind)                       ? Request::kTab
                                                              : Request::kNormal;
    // One opened through a borrower goes to its workspace, if there is one to give it.
    const auto &placedFor = placedAs.empty() ? application : placedAs;
    auto *borrower = behind ? borrowerFor(session, monotonicNow()) : nullptr;
    if (!borrower ||
        !workspaces_.openAside(identifier, placedFor, workspaceOf(*borrower), request)) {
      // What each stack shows before it opens, so one that opens without the focus can leave its
      // stack showing what it did.
      auto shownBefore = workspaces_.shown().layout.order();
      auto beside = request == Request::kTab ? tabOf : seat_.focus();
      auto opened = workspaces_.open(identifier, placedFor, beside, middle, request, behind);
      windows_.back().returned = opened == desktop::compositor::Workspaces::Opened::kReturned;
      if (behind) {
        placeBehind(identifier, shownBefore);
      }
    }

    // Where a window this program carried was dropped outweighs everything else: a person put it
    // there. It goes there from wherever it opened, as a window dragged there by its caption would.
    if (auto place =
            placement ? placements_.take(placement, session, monotonicNow()) : std::nullopt) {
      placeAt(identifier, *place);
    }
    if (workspaces_.shown().fullScreen() == identifier) {
      // As the fullscreen command does: no closing image, workspace slide or drop hint may cover
      // the fullscreen app.
      auto &scene = sceneOf(identifier);
      scene.settleEffects();
      scene.hint({}, 0);
    }
  }

  // A stop that asked every window to close is over once one opens.
  if (file_) {
    file_->resume();
  }
  arrange(identifier, Motion::kEase);

  if (behind) {
    // Its program being allowed to come forward soon after brings it forward.
    activations_.waiting(session, identifier, monotonicNow());
    redecorate();
  } else if (focusable) {
    focus(identifier);
  }

  return pair.second.release();
}

desktop::ChannelHandle Screen::openPopup(uint32_t owner, std::string application, uint64_t session,
                                         Payer payer, int32_t &x, int32_t &y, uint32_t aw,
                                         uint32_t ah, uint32_t &width, uint32_t &height,
                                         bool tooltip, ::PopupPlacement placement,
                                         desktop::SystemCallError &error) {
  auto *entry = entryFor(owner);
  if (!entry || (!tooltip && !focusedFor(owner)) || entry->content.empty() || !visible(owner)) {
    error = desktop::SystemCallError::kNotReady;
    return {};
  }
  PopupRequest request{x, y, aw, ah, width, height, placement};
  auto area = popupAreaFor(outputOf(owner), entry->content, request);
  if (!area) {
    error = desktop::SystemCallError::kInvalid;
    return {};
  }
  auto ox = desktop::compositor::logicalAt(entry->content.x, scale_);
  auto oy = desktop::compositor::logicalAt(entry->content.y, scale_);
  // The popups the replaced one opened go with it at the arrangement createWindow makes.
  replacePopup(owner, tooltip);
  error = desktop::SystemCallError::kNoMemory;
  auto channel = createWindow({}, ::WindowRole::OVERLAY, std::move(application), session,
                              std::move(payer), 0, owner, *area, tooltip);
  if (channel.isValid()) {
    windows_.back().popupRequest = request;
    x = int32_t(area->x) - ox;
    y = int32_t(area->y) - oy;
    width = area->width;
    height = area->height;
  }
  return channel;
}

std::optional<Rectangle> Screen::popupAreaFor(uint32_t key, const Rectangle &content,
                                              const PopupRequest &request) const {
  using desktop::compositor::logicalFor;
  auto cw = logicalFor(content.width, scale_);
  auto ch = logicalFor(content.height, scale_);
  // An anchor of no width or height counts as a unit wide or tall, so one on the content's top or
  // left edge is within it.
  if (int64_t(request.x) + std::max(request.anchorWidth, 1u) <= 0 ||
      int64_t(request.y) + std::max(request.anchorHeight, 1u) <= 0 || request.x >= int64_t(cw) ||
      request.y >= int64_t(ch)) {
    return std::nullopt;
  }
  // Placed in the output's own logical units, then moved to where it is among the others.
  auto screen = clearArea(key);
  auto x = desktop::compositor::logicalAt(content.x, scale_) + request.x - int32_t(screen.x);
  auto y = desktop::compositor::logicalAt(content.y, scale_) + request.y - int32_t(screen.y);
  Rectangle output{0, 0, screen.width, screen.height};
  auto area = request.placement == ::PopupPlacement::BELOW
                  ? desktop::compositor::popupArea(output, x, y, request.anchorHeight,
                                                   request.width, request.height)
                  : desktop::compositor::besideArea(output, x, y, request.anchorWidth,
                                                    request.width, request.height,
                                                    request.placement == ::PopupPlacement::LEFT);
  area.x += screen.x;
  area.y += screen.y;
  return area;
}

void Screen::replacePopup(uint32_t owner, bool tooltip) {
  for (auto &previous : windows_) {
    if (previous.popupOwner == owner && !previous.withdrawn && !previous.hidden &&
        previous.tooltip == tooltip) {
      previous.withdrawn = true;
      previous.service->close();
    }
  }
}

bool Screen::placePopup(uint32_t popup, const PopupRequest &request, int32_t &x, int32_t &y,
                        uint32_t &width, uint32_t &height, desktop::SystemCallError &error) {
  auto *entry = entryFor(popup);
  const auto *owner = entry ? entryFor(entry->popupOwner) : nullptr;
  if (!entry || entry->withdrawn || !owner || owner->withdrawn || owner->content.empty()) {
    error = desktop::SystemCallError::kNotReady;
    return false;
  }
  auto area = popupAreaFor(outputOf(entry->popupOwner), owner->content, request);
  auto overlay = std::ranges::find_if(
      overlays_, [popup](const Overlay &each) { return each.window == popup; });
  if (!area || overlay == overlays_.end()) {
    error = desktop::SystemCallError::kInvalid;
    return false;
  }
  entry->popupRequest = request;
  // Where its owner is now, which a shown popup is withdrawn for leaving.
  if (!entry->hidden) {
    entry->popupOwnerContent = owner->content;
    entry->popupScale = outputAt(owner->placedOn).scale;
  }
  overlay->area = *area;
  x = int32_t(area->x) - desktop::compositor::logicalAt(owner->content.x, scale_);
  y = int32_t(area->y) - desktop::compositor::logicalAt(owner->content.y, scale_);
  width = area->width;
  height = area->height;
  arrange();
  wake();
  return true;
}

bool Screen::showPopup(uint32_t popup, bool shown, int32_t &x, int32_t &y, uint32_t &width,
                       uint32_t &height, desktop::SystemCallError &error) {
  auto *entry = entryFor(popup);
  auto ownerId = entry ? entry->popupOwner : 0;
  const auto *owner = entryFor(ownerId);
  if (!entry || entry->withdrawn || !owner || owner->withdrawn || owner->content.empty()) {
    error = desktop::SystemCallError::kNotReady;
    return false;
  }
  auto overlay = std::ranges::find_if(
      overlays_, [popup](const Overlay &each) { return each.window == popup; });
  if (overlay == overlays_.end()) {
    error = desktop::SystemCallError::kInvalid;
    return false;
  }
  auto ox = desktop::compositor::logicalAt(owner->content.x, scale_);
  auto oy = desktop::compositor::logicalAt(owner->content.y, scale_);
  auto reshown = false;
  if (!shown) {
    // The arrangement takes it out of the scene and the seat, hands its focus on, and withdraws
    // the popups it opened, whose owner it no longer shows.
    entry->hidden = true;
  } else if (entry->hidden) {
    if (!visible(ownerId) || (!entry->tooltip && !focusedFor(ownerId))) {
      error = desktop::SystemCallError::kNotReady;
      return false;
    }
    auto area = popupAreaFor(outputOf(ownerId), owner->content, entry->popupRequest);
    if (!area) {
      error = desktop::SystemCallError::kInvalid;
      return false;
    }
    replacePopup(ownerId, entry->tooltip);
    entry->hidden = false;
    entry->popupOwnerContent = owner->content;
    entry->popupScale = outputAt(owner->placedOn).scale;
    // Above the overlays that opened while it was hidden, as a new popup would be.
    overlay->area = *area;
    std::rotate(overlay, overlay + 1, overlays_.end());
    overlay = overlays_.end() - 1;
    reshown = true;
  }
  x = int32_t(overlay->area.x) - ox;
  y = int32_t(overlay->area.y) - oy;
  width = overlay->area.width;
  height = overlay->area.height;
  auto focusing = reshown && !entry->tooltip;
  arrange();
  if (focusing) {
    focus(popup);
  }
  wake();
  return true;
}

Rectangle Screen::hudArea(const Hud &hud, uint32_t key) {
  if (hud.place == desktop::compositor::HudPlace::kOver) {
    const auto *over = entryFor(hud.over);
    if (!over || over->gone() || over->trusted || !visible(hud.over) || over->content.empty()) {
      return {};
    }
    using desktop::compositor::logicalAt;
    using desktop::compositor::logicalFor;
    return {logicalAt(over->content.x, scale_), logicalAt(over->content.y, scale_),
            logicalFor(over->content.width, scale_), logicalFor(over->content.height, scale_)};
  }
  auto screen = logicalArea(key);
  // Nothing of the session shows while it is locked, the panel included.
  const auto *shown = workspaces_.shownOn(key);
  auto bare =
      (shown && shown->fullScreen()) || hud.place == desktop::compositor::HudPlace::kLockedToast;
  auto top = bare ? cameraRowsOn(outputAt(key)) : reservedOn(key);
  Rectangle output{0, 0, screen.width, screen.height};
  Rectangle area;
  if (hud.place == desktop::compositor::HudPlace::kCaret) {
    auto caret = hud.caret;
    caret.x -= screen.x;
    caret.y -= screen.y;
    area = desktop::compositor::caretArea(output, top, caret, hud.width, hud.height);
  } else {
    area = desktop::compositor::hudArea(output, top, hud.place, hud.width, hud.height);
  }
  return {screen.x + area.x, screen.y + area.y, area.width, area.height};
}

Rectangle Screen::caretOf(uint32_t window) {
  using desktop::compositor::logicalAt;
  using desktop::compositor::logicalFor;
  const auto *entry = entryFor(window);
  if (!entry || entry->gone() || !visible(window)) {
    return {};
  }
  const auto &content = entry->content;
  auto caret = entry->service->caret().meet(
      {0, 0, logicalFor(content.width, scale_), logicalFor(content.height, scale_)});
  if (caret.empty()) {
    return {};
  }
  return {logicalAt(content.x, scale_) + caret.x, logicalAt(content.y, scale_) + caret.y,
          caret.width, caret.height};
}

Rectangle Screen::trustedArea(uint32_t width, uint32_t height, uint32_t key) const {
  auto screen = logicalArea(key);
  auto area = desktop::compositor::trustedArea({0, 0, screen.width, screen.height}, width, height);
  return {screen.x + area.x, screen.y + area.y, area.width, area.height};
}

bool Screen::resizeTrusted(uint32_t window, uint32_t &width, uint32_t &height) {
  auto *entry = entryFor(window);
  if (!entry || !entry->trusted) {
    return false;
  }
  entry->trustedWidth = width;
  entry->trustedHeight = height;
  auto area = trustedArea(width, height, entry->output);
  width = area.width;
  height = area.height;
  arrange();
  wake();
  return true;
}

desktop::ChannelHandle Screen::openHud(std::string application, uint64_t session, Payer payer,
                                       uint32_t &width, uint32_t &height, ::HudPlacement placement,
                                       bool interactive, uint32_t over, int32_t &x, int32_t &y,
                                       desktop::SystemCallError &error) {
  // A closed HUD surface still counts against the overlay limit until it is swept.
  reap();
  using desktop::compositor::HudPlace;
  Hud hud{placement == ::HudPlacement::NOTIFICATION   ? HudPlace::kNotification
          : placement == ::HudPlacement::OVER         ? HudPlace::kOver
          : placement == ::HudPlacement::TOAST        ? HudPlace::kToast
          : placement == ::HudPlacement::LOCKED_TOAST ? HudPlace::kLockedToast
          : placement == ::HudPlacement::CARET        ? HudPlace::kCaret
                                                      : HudPlace::kLauncher,
          width, height, over};
  // One beside the caret types into the current window, which has to have the focus to lend it: the
  // panel or another of its surfaces may have it.
  if (hud.place == HudPlace::kCaret && !locked_ && !trusted_) {
    noticeCurrent();
    if (current_ && !focusIsIn(current_)) {
      focus(current_);
    }
    if (current_ && focusIsIn(current_)) {
      hud.into = seat_.focus();
      hud.caret = caretOf(hud.into);
    }
  }
  auto area = hudArea(hud, workspaces_.current());
  // Only over a window listed and on screen.
  if (hud.place == HudPlace::kOver) {
    auto list = listed();
    if (area.empty() || std::ranges::find(list, over, &Listed::identifier) == list.end()) {
      error = desktop::SystemCallError::kNotFound;
      return {};
    }
  }
  error = desktop::SystemCallError::kNoMemory;
  auto channel =
      createWindow({}, ::WindowRole::OVERLAY, std::move(application), session, std::move(payer), 0,
                   0, area, !interactive, ::Presentation::NORMAL, &hud);
  if (channel.isValid()) {
    x = static_cast<int32_t>(area.x);
    y = static_cast<int32_t>(area.y);
    width = area.width;
    height = area.height;
  }
  return channel;
}

bool Screen::resizeHud(uint32_t window, uint32_t &width, uint32_t &height) {
  auto *entry = entryFor(window);
  if (!entry || !entry->hud) {
    return false;
  }
  entry->hudRequest.width = width;
  entry->hudRequest.height = height;
  // One over a window takes the window's size whatever was asked, and has none once the window has
  // gone.
  auto area = hudArea(entry->hudRequest, entry->output);
  if (area.empty()) {
    return false;
  }
  width = area.width;
  height = area.height;
  arrange();
  wake();
  return true;
}

Rectangle Screen::menuArea(uint32_t key, const Rectangle &anchor, uint32_t width,
                           uint32_t height) const {
  using desktop::compositor::logicalAt;
  auto screen = clearArea(key);
  auto top = logicalAt(anchor.y, scale_);
  auto bottom = logicalAt(anchor.bottom(), scale_);
  auto area = desktop::compositor::popupArea({0, 0, screen.width, screen.height},
                                             logicalAt(anchor.x, scale_) - screen.x, top - screen.y,
                                             static_cast<uint32_t>(bottom - top), width, height);
  return {screen.x + area.x, screen.y + area.y, area.width, area.height};
}

desktop::ChannelHandle Screen::openMenu(uint32_t owner, std::string application, uint64_t session,
                                        Payer payer, uint32_t &width, uint32_t &height, int32_t &x,
                                        int32_t &y, desktop::SystemCallError &error) {
  auto *entry = entryFor(owner);
  if (!entry || !focusedFor(owner) || entry->content.empty() || !visible(owner)) {
    error = desktop::SystemCallError::kNotReady;
    return {};
  }
  // A menu the panel asked for hangs from the panel's control, and only that one menu does.
  auto barAnchor = std::exchange(entry->barAnchor, {});
  auto area =
      menuArea(outputOf(owner), barAnchor.empty() ? entry->menuAnchor : barAnchor, width, height);
  auto ox = desktop::compositor::logicalAt(entry->content.x, scale_);
  auto oy = desktop::compositor::logicalAt(entry->content.y, scale_);
  replacePopup(owner, false);
  error = desktop::SystemCallError::kNoMemory;
  auto channel =
      createWindow({}, ::WindowRole::OVERLAY, std::move(application), session, std::move(payer), 0,
                   owner, area, false, ::Presentation::NORMAL, nullptr, true);
  if (channel.isValid()) {
    // The size asked for, which arrangements place again, rather than what this output held it to.
    auto &made = windows_.back();
    made.menuWidth = width;
    made.menuHeight = height;
    made.barAnchor = barAnchor;
    x = int32_t(area.x) - ox;
    y = int32_t(area.y) - oy;
    width = area.width;
    height = area.height;
  }
  return channel;
}

bool Screen::resizeMenu(uint32_t window, uint32_t &width, uint32_t &height) {
  auto *entry = entryFor(window);
  auto *owner = entry && entry->menu ? entryFor(entry->popupOwner) : nullptr;
  if (!owner) {
    return false;
  }
  entry->menuWidth = width;
  entry->menuHeight = height;
  auto area = menuArea(outputOf(entry->popupOwner), anchorOf(*entry, *owner), width, height);
  width = area.width;
  height = area.height;
  arrange();
  wake();
  return true;
}

desktop::ChannelHandle Screen::connectWindow(uint32_t identifier, desktop::SystemCallError &error) {
  // Enough for a Vulkan surface, its swapchain, and the one it replaces.
  constexpr size_t kMaximumConnections = 8;

  auto *entry = entryFor(identifier);
  if (!entry || entry->gone()) {
    error = desktop::SystemCallError::kNotFound;
    return {};
  }
  if (entry->connections.size() >= kMaximumConnections) {
    error = desktop::SystemCallError::kNoMemory;
    return {};
  }
  try {
    auto pair = desktop::base::Channel::create();
    auto server = std::make_unique<desktop::rpc::Window::Server>(executor_, std::move(pair.first),
                                                                 *entry->service);
    // Reaped in the pass wake() starts, as the window's own channel is.
    server->onEnded([](void *screen) { static_cast<Screen *>(screen)->wake(); }, this);
    server->start();
    entry->connections.push_back(std::move(server));
    return pair.second.release();
  } catch (const std::exception &) {
    error = desktop::SystemCallError::kNoMemory;
    return {};
  }
}

desktop::ChannelHandle Screen::embedSurface(uint32_t identifier, Payer payer, uint32_t &surface,
                                            desktop::SystemCallError &error) {
  auto *entry = entryFor(identifier);
  if (!entry || entry->gone()) {
    error = desktop::SystemCallError::kNotFound;
    return {};
  }
  if (entry->embedded.size() >= desktop::window::kMaximumEmbedded) {
    error = desktop::SystemCallError::kNoMemory;
    return {};
  }
  try {
    auto pair = desktop::base::Channel::create();
    auto &output = outputAt(entry->placedOn);
    // Numbered among the windows, since the Scene finds both by their identifiers.
    auto id = nextWindow_++;
    auto service = std::make_unique<WindowService>(
        executor_, output.scene, *this, [this] { wake(); }, id, std::string());
    service->serveEmbedded();
    service->setPayer(std::move(payer));
    service->setTimed([this] { releaseTimed(); });
    // An embedded surface is shown on its window's output.
    service->setRefreshed([this, identifier] { return refreshOf(identifier); });
    service->compose(compositionOf(output));
    auto server =
        std::make_unique<desktop::rpc::Window::Server>(executor_, std::move(pair.first), *service);
    // Reaped in the pass wake() starts, as a window's channel is.
    server->onEnded([](void *screen) { static_cast<Screen *>(screen)->wake(); }, this);
    server->start();
    output.scene.embed(identifier, id, {});
    entry->embedded.push_back({std::move(service), std::move(server)});
    surface = id;
    return pair.second.release();
  } catch (const std::exception &) {
    error = desktop::SystemCallError::kNoMemory;
    return {};
  }
}

void Screen::placeSurface(uint32_t identifier, uint32_t surface, Rectangle area) {
  auto *entry = entryFor(identifier);
  if (!entry) {
    return;
  }
  for (auto &embedded : entry->embedded) {
    if (embedded.service->identifier() == surface) {
      outputAt(entry->placedOn).scene.embed(identifier, surface, area);
      // Its configuration is its area's size in pixels; see Window.embed.
      embedded.service->reconfigure(area.width, area.height, desktop::window::kUnitScale);
      return;
    }
  }
}

void Screen::reap() {
  uint32_t successor = 0;
  auto motion = Motion::kSnap;
  // What served a window before another program, or none, had it goes as a window's does.
  std::erase_if(retired_, [](const Entry &entry) {
    auto ended = [](WindowService &service, const desktop::rpc::Window::Server &server) {
      if (!server.finished()) {
        return false;
      }
      service.disconnected(&server.transport());
      return server.idle();
    };
    return ended(*entry.service, *entry.server) &&
           std::ranges::all_of(
               entry.connections,
               [&](const auto &connection) { return ended(*entry.service, *connection); }) &&
           std::ranges::all_of(entry.embedded, [&](const auto &embedded) {
             return ended(*embedded.service, *embedded.server);
           });
  });
  for (auto entry = windows_.begin(); entry != windows_.end();) {
    // What drew a sleeping window may go, as the Shell starting again does, and another draws it.
    if (entry->asleep && entry->server && entry->server->finished()) {
      entry->service->disconnected(&entry->server->transport());
      if (entry->server->idle()) {
        entry->server.reset();
      }
    }
    if (!entry->gone()) {
      // A closed connection's buffers go once nothing shows them; its server goes once no call on
      // it is still being answered.
      std::erase_if(entry->connections, [&entry](const auto &connection) {
        if (!connection->finished()) {
          return false;
        }
        entry->service->disconnected(&connection->transport());
        return connection->idle();
      });
      // An embedded surface whose channel has closed takes no more calls, leaves the window as it
      // next shows a buffer, so the window can draw what goes in its place first, and goes, giving
      // the window room for another (Window.embed), once no call on it is still being answered:
      // its waits for a configuration go now, and a commit once a pass answers it.
      std::erase_if(entry->embedded, [this, &entry](const auto &embedded) {
        if (!embedded.server->finished()) {
          return false;
        }
        auto surface = embedded.service->identifier();
        entry->service->forgetEmbedded(surface);
        outputAt(entry->placedOn).scene.unembed(surface);
        embedded.service->disconnected(&embedded.server->transport());
        return embedded.server->idle();
      });
      ++entry;
      continue;
    }

    auto identifier = entry->service->identifier();
    if (entry->popupOwner && seat_.focus() == identifier) {
      if (auto next = successorOf(identifier)) {
        successor = next;
      }
    }
    // An interactive HUD surface closing with focus gives it back to the window that had it, if
    // that is still open and shown. Checked before erasing, but it may close in this same sweep.
    if ((entry->hud || entry->trusted) && seat_.focus() == identifier && entry->returnFocus &&
        entry->returnFocus != identifier) {
      auto *returning = entryFor(entry->returnFocus);
      if (returning && !returning->gone() && visible(entry->returnFocus)) {
        successor = entry->returnFocus;
      }
    }
    if (trusted_ == identifier) {
      trusted_ = 0;
    }
    if (lockWindow_ == identifier) {
      lockWindow_ = 0;
    }
    if (dragIcon_ == identifier) {
      dragIcon_ = 0;
    }
    if (dropTarget_ == identifier) {
      dropTarget_ = 0;
      dropItems_ = nullptr;
    }
    // A drag whose window went ends with it.
    if (seat_.dragSource() == identifier) {
      cancelDrag(identifier);
    }

    std::erase_if(overlays_,
                  [identifier](const Overlay &overlay) { return overlay.window == identifier; });

    attended(identifier, false);
    statuses_.forget(identifier);

    // Closed for good, unless the computer is stopping, when what is open is to come back.
    if (!file_ || !file_->held()) {
      forgetRestore(*entry);
    }

    // Harmless for an overlay or the panel, which no workspace holds. A tab that closed leaves its
    // stack showing another, which takes focus if it had it.
    if (auto shown = workspaces_.forget(identifier)) {
      successor = shown;
    }
    auto &output = outputAt(entry->placedOn);
    output.scene.forget(identifier, onGpu(output) ? monotonicNow() : 0);
    entry = windows_.erase(entry);
    motion = Motion::kEase;
  }

  arrange(successor, motion);
  noteFocus();
}

desktop::base::Async<bool> Screen::keepForStop() {
  auto saved = !file_ || co_await file_->hold();
  co_return co_await records_.flush() && saved;
}

uint32_t Screen::closeAllWindows() {
  command(desktop::compositor::Command::kReleaseCapture);
  uint32_t asked = 0;
  for (auto &entry : windows_) {
    // One asleep has no program to ask, and stays as it is for the next start.
    if (entry.asleep) {
      continue;
    }
    // Including the panel: it is a client like any other, and a stop that left it running would
    // leave a launcher on screen.
    entry.service->close(true);
    ++asked;
  }

  return asked;
}

void Screen::closeWindow(uint32_t identifier) {
  if (seat_.relativeOwner() == identifier || seat_.keyboardOwner() == identifier) {
    command(desktop::compositor::Command::kReleaseCapture);
  }
  auto *service = windowFor(identifier);
  if (service == nullptr || closeAsleep(identifier)) {
    return;
  }

  // Only asks. The window belongs to the client until its channel closes, and the client decides
  // what closing means (saving, prompting or refusing). The window is removed when the channel
  // closes, which the server reports as its loop ends and reap() sweeps.
  desktop::base::logInfo("Asking window %u to close.", identifier);
  service->close();
}

const Screen::Overlay *Screen::overlayFor(uint32_t identifier) const {
  for (const auto &overlay : overlays_) {
    if (overlay.window == identifier) {
      return &overlay;
    }
  }

  return nullptr;
}

WindowService *Screen::windowFor(uint32_t identifier) {
  auto *entry = entryFor(identifier);
  return entry ? entry->service.get() : nullptr;
}

Screen::Entry *Screen::entryFor(uint32_t identifier) {
  for (auto &entry : windows_) {
    if (entry.service->identifier() == identifier) {
      return &entry;
    }
  }

  return nullptr;
}

bool Screen::focusedProgram(uint32_t window) {
  const auto *focused = entryFor(seat_.focus());
  const auto *asking = entryFor(window);
  return focused && asking && (drawerOf(*focused) == drawerOf(*asking));
}

desktop::base::Async<desktop::SystemCallError>
Screen::offers(uint32_t window, std::vector<std::string> paths, bool write) {
  const auto *entry = entryFor(window);
  co_return co_await sessionOffers(entry ? drawerSessionOf(*entry) : 0, std::move(paths), write);
}

desktop::base::Async<desktop::SystemCallError>
Screen::sessionOffers(uint64_t session, std::vector<std::string> paths, bool write) {
  if (!session) {
    co_return desktop::SystemCallError::kAccessDenied;
  }
  auto opened = co_await desktop::base::openService(executor_, "open");
  if (!opened.ok()) {
    desktop::base::logWarning("Files were not offered, as the Open service could not be reached to "
                              "check them: %ld.",
                              static_cast<long>(opened.status()));
    co_return desktop::SystemCallError::kAccessDenied;
  }
  desktop::base::rpc::Client transport(executor_, opened.handles.service.take(),
                                       desktop::rpc::Open::kInterfaceId);
  desktop::rpc::Open::Client broker(transport);
  transport.start();
  auto request = broker.seesRequest();
  request.setSession(session);
  auto files = request.initFiles(static_cast<unsigned>(paths.size()));
  for (unsigned index = 0; index < files.size(); ++index) {
    files[index].setPath(paths[index].c_str());
    files[index].setWrite(write);
  }
  auto answer = co_await request.send();
  transport.stop();
  if (!answer.ok() && (answer.status() != desktop::SystemCallError::kAccessDenied)) {
    desktop::base::logWarning("Files offered could not be checked: %ld.",
                              static_cast<long>(answer.status()));
    co_return desktop::SystemCallError::kAccessDenied;
  }
  co_return answer.status();
}

desktop::ChannelHandle Screen::adopt(uint64_t peer, std::string application, uint64_t session,
                                     desktop::SystemCallError &error) {
  auto found = std::ranges::find_if(windows_, [peer](const Entry &entry) {
    return peer && (entry.channel == peer) && !entry.gone();
  });
  // A dialog or a tiled window: neither a panel nor an overlay of any kind.
  if ((found == windows_.end()) || found->panelOutput || overlayFor(found->service->identifier())) {
    error = desktop::SystemCallError::kInvalid;
    return {};
  }
  if (found->drawerSession) {
    error = desktop::SystemCallError::kBusy;
    return {};
  }

  desktop::base::ChannelPair pair;
  try {
    pair = desktop::base::ChannelRef::create();
  } catch (const std::exception &) {
    error = desktop::SystemCallError::kNoMemory;
    return {};
  }
  auto channelId = pair.first.id();
  auto server = std::make_unique<desktop::rpc::Window::Server>(executor_, std::move(pair.first),
                                                               *found->service);
  server->onEnded([](void *screen) { static_cast<Screen *>(screen)->wake(); }, this);
  server->start();

  // Every other channel to it closes, and goes as a closed connection does once no call on it is
  // still being answered, the one handed over among them, whose buffers go with it.
  for (auto &connection : found->connections) {
    connection->close();
  }
  found->server->close();
  found->connections.push_back(std::exchange(found->server, std::move(server)));
  found->channel = channelId;
  found->drawer = std::move(application);
  found->drawerSession = session;

  // And so does what was opened through it: dialogs, popups and menus, and theirs, which their
  // owner's closing ends as their own channels' closing does.
  std::vector<uint32_t> opened{found->service->identifier()};
  for (size_t at = 0; at < opened.size(); ++at) {
    for (auto &entry : windows_) {
      auto child = entry.service->identifier();
      if (((entry.parent == opened[at]) || (entry.popupOwner == opened[at])) &&
          (std::ranges::find(opened, child) == opened.end())) {
        for (auto &connection : entry.connections) {
          connection->close();
        }
        entry.server->close();
        opened.push_back(child);
      }
    }
  }
  wake();
  return pair.second.release();
}

bool Screen::chooseCursor(uint32_t identifier, std::string_view name) {
  auto *entry = entryFor(identifier);
  if (entry == nullptr || (!name.empty() && !cursors_.contains(name))) {
    return false;
  }

  entry->cursor = name;
  entry->picture.reset();
  recursor();
  return true;
}

bool Screen::pictureCursor(uint32_t identifier, std::shared_ptr<const Scene::Picture> picture) {
  auto *entry = entryFor(identifier);
  if (entry == nullptr) {
    return false;
  }

  entry->cursor.clear();
  entry->picture = std::move(picture);
  recursor();
  return true;
}

bool Screen::startDrag(uint32_t window, std::string application, uint64_t session, Payer payer,
                       std::shared_ptr<const desktop::compositor::Clip> items,
                       std::vector<desktop::window::DragFile> files, uint8_t actions,
                       uint32_t iconWidth, uint32_t iconHeight, uint32_t hotspotX,
                       uint32_t hotspotY, bool carries, desktop::ChannelHandle &icon,
                       desktop::SystemCallError &error) {
  if (trusted_ || locked_ || !seat_.canDrag(window)) {
    error = desktop::SystemCallError::kNotReady;
    return false;
  }

  // The icon first, so a drag that cannot have the icon it asked for does not start.
  dragIconWidth_ = iconWidth;
  dragIconHeight_ = iconHeight;
  dragHotspotX_ = std::min(hotspotX, iconWidth);
  dragHotspotY_ = std::min(hotspotY, iconHeight);
  if (iconWidth && iconHeight) {
    reap();
    icon =
        createWindow({}, ::WindowRole::OVERLAY, std::move(application), session, std::move(payer),
                     0, 0, dragIconArea(), true, ::Presentation::NORMAL, nullptr, false, true);
    if (!icon.isValid()) {
      error = desktop::SystemCallError::kNoMemory;
      return false;
    }
  }

  std::vector<std::string> formats;
  for (const auto &format : items->formats()) {
    formats.push_back(format.name);
  }
  std::vector<Delivery> deliveries;
  seat_.startDrag(window, actions, std::move(formats), deliveries);
  dragItems_ = std::move(items);
  dragFiles_ = std::move(files);
  // The files are the program's drawing the window, which for a dialog taken over is the one
  // that took it.
  const auto *dragging = entryFor(window);
  dragSession_ = dragging ? drawerSessionOf(*dragging) : session;
  dragCarries_ = carries;
  dropItems_ = nullptr;
  dropTarget_ = 0;
  deliver(deliveries);
  drawn_ = seat_.pointing();
  redecorate();
  followCarried();
  recursor();
  return true;
}

bool Screen::acceptDrag(uint32_t window, uint8_t action, desktop::SystemCallError &error) {
  if (seat_.dragTarget() != window) {
    error = desktop::SystemCallError::kNotReady;
    return false;
  }
  if (!seat_.acceptDrag(window, action)) {
    error = desktop::SystemCallError::kInvalid;
    return false;
  }
  followCarried();
  recursor();
  return true;
}

void Screen::cancelDrag(uint32_t source) {
  if (!seat_.dragSource() || (source && seat_.dragSource() != source)) {
    return;
  }
  std::vector<Delivery> deliveries;
  seat_.cancelDrag(deliveries);
  deliver(deliveries);
  endDrag(0);
}

desktop::base::Async<std::shared_ptr<const desktop::compositor::Clip>>
Screen::droppedOnceGiven(uint32_t window) {
  while (giving_) {
    co_await given_;
  }
  co_return dropped(window);
}

desktop::base::Task Screen::giveDropped(uint64_t target, uint64_t source,
                                        std::vector<desktop::window::DragFile> files) {
  auto opened = co_await desktop::base::openService(executor_, "open");
  if (opened.ok()) {
    desktop::base::rpc::Client transport(executor_, opened.handles.service.take(),
                                         desktop::rpc::Open::kInterfaceId);
    desktop::rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.giveRequest();
    request.setSession(target);
    request.setGrantor(source);
    auto given = request.initFiles(static_cast<unsigned>(files.size()));
    for (unsigned index = 0; index < given.size(); ++index) {
      given[index].setPath(files[index].path.c_str());
      given[index].setWrite(files[index].write);
    }
    auto answer = co_await request.send();
    transport.stop();
    if (!answer.ok()) {
      desktop::base::logWarning("Files dropped on a window were not given to its program: %ld.",
                                static_cast<long>(answer.status()));
    }
  } else {
    desktop::base::logWarning("Files dropped on a window were not given, as the Open service "
                              "could not be reached: %ld.",
                              static_cast<long>(opened.status()));
  }
  --giving_;
  given_.notify();
}

Rectangle Screen::dragIconArea() const {
  auto x = logicalPoint(seat_.x(), scale_) - static_cast<int32_t>(dragHotspotX_);
  auto y = logicalPoint(seat_.y(), scale_) - static_cast<int32_t>(dragHotspotY_);
  return hold(outputUnder(seat_.x(), seat_.y()), x, y, dragIconWidth_, dragIconHeight_);
}

void Screen::moveDragIcon() {
  auto found = std::ranges::find_if(
      overlays_, [this](const Overlay &overlay) { return overlay.window == dragIcon_; });
  if (!dragIcon_ || found == overlays_.end()) {
    return;
  }
  // A window carried to something that takes it is shown there by what took it.
  auto area = dragCarries_ && seat_.dragAction() ? Rectangle{} : dragIconArea();
  if (area == found->area) {
    return;
  }
  found->area = area;

  // Only the icon moves, so it is placed again on its own rather than arranging every window,
  // unless it crossed to another output, whose scene it goes to.
  auto *entry = entryFor(dragIcon_);
  auto key = outputOf(dragIcon_);
  if (!entry || entry->placedOn != key) {
    arrange();
    wake();
    return;
  }
  auto &output = outputAt(key);
  auto frame = overlayArea(output, area);
  output.scene.place(dragIcon_, frame, frame, Scene::Surface::kIcon);
  output.scene.raise(dragIcon_);
  wake();
}

void Screen::endDrag(uint32_t target) {
  if (target) {
    dropItems_ = std::move(dragItems_);
    dropTarget_ = target;

    // The files go to the program the target belongs to before it can read what was dropped, since
    // it is told of the drop already and may open them as soon as it reads their paths. Counted
    // now, since the task giving them first runs on a later turn.
    const auto *entry = entryFor(target);
    auto session = entry ? drawerSessionOf(*entry) : 0;
    if (!dragFiles_.empty() && session && dragSession_ && (session != dragSession_)) {
      ++giving_;
      executor_.spawn(giveDropped(session, dragSession_, std::move(dragFiles_)));
    }
  }
  dragItems_ = nullptr;
  dragFiles_.clear();
  dragSession_ = 0;
  if (dragCarries_) {
    dragCarries_ = false;
    carriedShown_ = false;
    hint(0, {}, 0);
  }

  // Off the screen at once; its client closes it once it hears the drag ended.
  if (auto *entry = entryFor(dragIcon_)) {
    entry->withdrawn = true;
    entry->service->close();
    outputAt(entry->placedOn).scene.place(dragIcon_, {}, {});
    wake();
  }
  dragIcon_ = 0;
  drawn_ = seat_.pointing();
  redecorate();
  recursor();
}

std::optional<Screen::Place> Screen::carriedPlace(uint32_t &key, Rectangle &shown) {
  // No window the workspaces hold has this number: windows are numbered from one up.
  constexpr uint32_t kCarried = std::numeric_limits<uint32_t>::max();
  key = outputUnder(seat_.x(), seat_.y());
  auto *over = workspaces_.shownOn(key);
  if (over == nullptr || over->fullScreen()) {
    return std::nullopt;
  }
  auto x = workspaceX(key, seat_.x());
  auto y = workspaceY(key, seat_.y());
  auto drop = over->layout.dropAt(kCarried, x, y);
  Rectangle area;
  if (drop.floats) {
    using desktop::compositor::Frame;
    area = floatingAt(std::max(over->layout.width() / 2, Frame::kMinimumWidth),
                      std::max(over->layout.height() / 2, Frame::kMinimumHeight), x, y);
  } else if (drop.beside) {
    area = drop.area;
  } else {
    return std::nullopt;
  }
  shown = onScreen(key, area);
  return Place{over->identifier, x, y};
}

void Screen::followCarried() {
  if (!dragCarries_) {
    return;
  }
  uint32_t key = 0;
  Rectangle shown;
  auto taken = seat_.dragAction() != desktop::window::kDragNone;
  carriedShown_ = !taken && carriedPlace(key, shown).has_value();
  hint(key, carriedShown_ ? shown : Rectangle{},
       carriedShown_ && onGpu(outputAt(key)) ? monotonicNow() : 0);
  moveDragIcon();
}

bool Screen::placeAt(uint32_t window, const Place &place) {
  auto position = workspaces_.find(place.workspace);
  if (position >= workspaces_.count()) {
    return false;
  }
  auto &over = workspaces_.at(position);
  carryTo(window, over);
  auto *home = workspaces_.holding(window);
  if (home != &over) {
    return false;
  }

  // As a caption dropped there: over a stack's caption it joins it, near an edge it takes that
  // half, and in the middle it floats with its caption under the point, unless it is already
  // where it would go.
  auto drop = over.layout.dropAt(window, place.x, place.y);
  auto floating = over.floating.holds(window);
  if (drop.floats && floating) {
    auto area = floatAround(window, place.x, place.y);
    over.floating.move(window, area.x, area.y);
    raise(over.floating, window);
    arrange(window, Motion::kEase);
    focus(window);
  } else if (drop.floats) {
    toFloating(window, floatAround(window, place.x, place.y));
  } else if (drop.beside) {
    toTiled(window, drop);
  } else {
    if (over.layout.holds(window)) {
      over.layout.select(window);
    }
    arrange(window, Motion::kEase);
    focus(window);
  }
  if (onGpu(outputAt(over.output))) {
    outputAt(over.output)
        .scene.confirmDrop(onScreen(over.output, over.areaOf(window)), monotonicNow());
  }
  wake();
  return true;
}

desktop::SystemCallError Screen::placeWindow(uint32_t window, uint64_t session,
                                             uint32_t placement) {
  auto place = placements_.take(placement, session, monotonicNow());
  if (!place) {
    return desktop::SystemCallError::kNotFound;
  }
  placeAt(window, *place);
  return desktop::SystemCallError::kSuccess;
}

bool Screen::capturePointer(uint32_t identifier, bool enabled) {
  std::vector<Delivery> deliveries;
  auto accepted = seat_.setRelativePointer(identifier, enabled, deliveries);
  if (accepted && enabled) {
    out().scene.settleWorkspace();
    wake();
  }
  deliver(deliveries);
  recursor();
  return accepted;
}

bool Screen::captureKeyboard(uint32_t identifier, bool enabled) {
  std::vector<Delivery> deliveries;
  auto accepted = seat_.setKeyboardCapture(identifier, enabled, deliveries);
  deliver(deliveries);
  return accepted;
}

void Screen::recursor() {
  // Capture transitions also change chrome hover without moving the desktop pointer.
  if (drawn_ != seat_.pointing()) {
    drawn_ = seat_.pointing();
    redecorate();
  }
  auto touched = seat_.source() == desktop::compositor::PointerSource::kTouch;
  auto part = seat_.partUnderCursor();
  auto window = seat_.underCursor();

  std::string_view name = desktop::icons::cursors::kArrow;
  std::optional<std::shared_ptr<const Scene::Picture>> picture;
  if (part == Part::kContent) {
    const auto *entry = entryFor(window);
    auto hidden = entry && entry->picture && !*entry->picture;
    if (!touched && entry) {
      mouseContent_ = {window, entry->cursor, entry->picture};
    }
    if (touched && entry && !hidden && mouseContent_.window == window) {
      picture = mouseContent_.picture;
      if (!mouseContent_.name.empty()) {
        name = mouseContent_.name;
      }
    } else if (entry && entry->picture) {
      picture = entry->picture;
    } else if (entry && !entry->cursor.empty()) {
      name = entry->cursor;
    }
  } else if (desktop::compositor::resizes(part)) {
    // Every edge of a floating window moves; a tiled window's only where it is a divider.
    const auto *under = workspaces_.holding(window);
    const auto &layout = under ? under->layout : this->layout();
    name = desktop::compositor::cursorFor(
        under && under->floating.holds(window) ? part : layout.reach(window, part));
  } else {
    name = desktop::compositor::cursorFor(part);
  }

  if (seat_.relativeOwner()) {
    name = {};
    picture.reset();
  }
  if (selecting_) {
    name = desktop::icons::cursors::kCrosshair;
    picture.reset();
  }

  // A drag a mouse holds shows what dropping it where it is would do.
  if (seat_.dragSource() && !touched) {
    picture.reset();
    switch (seat_.dragAction()) {
    case desktop::window::kDragMove:
      name = desktop::icons::cursors::kDragMove;
      break;
    case desktop::window::kDragCopy:
      name = desktop::icons::cursors::kDragCopy;
      break;
    case desktop::window::kDragLink:
      name = desktop::icons::cursors::kDragLink;
      break;
    default:
      // A carried window released where nothing takes it still goes somewhere.
      name =
          carriedShown_ ? desktop::icons::cursors::kDragMove : desktop::icons::cursors::kNotAllowed;
      break;
    }
  }
  if (picture) {
    if (shownPicture_ && *shownPicture_ == *picture) {
      return;
    }
    shownPicture_ = picture;
    shown_.clear();
    for (auto &output : outputs_) {
      showCursorPicture(*output);
    }
    cursorChanged(true);
    return;
  }
  if (!shownPicture_ && name == shown_) {
    return;
  }

  shownPicture_.reset();
  shown_ = name;
  for (auto &output : outputs_) {
    showCursorPicture(*output);
  }
  cursorChanged(true);
}

void Screen::cursorChanged(bool image) {
  for (auto &output : outputs_) {
    if (!output->cursorPlane.started()) {
      continue;
    }
    if (image) {
      output->cursorPlane.imageChanged();
    }
    output->cursorPlane.moved(output->scene.cursorX(), output->scene.cursorY(),
                              output->scene.cursorShown());
    if (!output->cursorSending &&
        (output->cursorPlane.next() != desktop::compositor::CursorPlane::Step::kNone)) {
      output->cursorSending = true;
      executor_.spawn(sendCursor(*output));
    }
  }

  // Input can damage a scene without moving what a display draws, and each Scene draws the cursor
  // its display does not.
  noticeCurrent();
  for (auto &output : outputs_) {
    if (output->active &&
        (!output->cursorPlane.on() || output->scene.dirty() || output->scene.animating())) {
      wake(*output);
    }
  }
}

desktop::base::Task Screen::sendCursor(Output &output) {
  using Step = desktop::compositor::CursorPlane::Step;
  auto stop = [this, &output](const char *what, desktop::SystemCallError status) {
    desktop::base::logWarning(
        "Output %u's display could not %s (%ld); the compositor draws the cursor there.",
        output.identifier, what, static_cast<long>(status));
    stopCursorPlane(output);
    wake(output);
  };

  for (;;) {
    auto step = output.cursorPlane.next();
    if (step == Step::kNone) {
      break;
    }

    if (step == Step::kImage) {
      output.cursorPlane.sendingImage();

      // Too large for a message, or no cursor at all: the Scene draws that, and the display shows
      // nothing until the next picture.
      auto image = output.scene.cursorImage(desktop::window::kMaximumCursorSide,
                                            desktop::window::kMaximumCursorBytes, output.composing);
      if (!image) {
        output.cursorPlane.answered(false);
        output.scene.setCursorOnDisplay(false);
        wake(output);
        continue;
      }

      auto request = output.display->setCursorRequest();
      request.setWidth(image->width);
      request.setHeight(image->height);
      request.setHotspotX(image->hotspotX);
      request.setHotspotY(image->hotspotY);
      request.setPixels(capnp::Data::Reader(reinterpret_cast<const uint8_t *>(image->pixels.data()),
                                            image->pixels.size() * sizeof(uint32_t)));
      auto answered = co_await request.send();
      if (!output.cursorPlane.started()) {
        break;
      }
      if (!answered.ok()) {
        if (answered.status() == desktop::SystemCallError::kNoCall) {
          desktop::base::logInfo("Output %u's display draws no cursor; the compositor draws it.",
                                 output.identifier);
          output.cursorPlane.stop();
        } else {
          stop("take the cursor's picture", answered.status());
        }
        break;
      }
      output.cursorPlane.answered(true);
      output.scene.setCursorOnDisplay(true);
      wake(output);
      continue;
    }

    auto move = output.cursorPlane.sendingMove();
    auto request = output.display->moveCursorRequest();
    request.setX(move.x);
    request.setY(move.y);
    request.setVisible(move.visible);
    auto answered = co_await request.send();
    if (!output.cursorPlane.started()) {
      break;
    }
    if (!answered.ok()) {
      stop("move the cursor", answered.status());
      break;
    }
  }
  output.cursorSending = false;
}

void Screen::stopCursorPlane(Output &output) {
  if (!output.cursorPlane.started()) {
    return;
  }
  auto shown = output.cursorPlane.on();
  output.cursorPlane.stop();
  output.scene.setCursorOnDisplay(false);
  if (shown && output.display != nullptr) {
    executor_.spawn(hideCursorPlane(output));
  }
}

desktop::base::Task Screen::hideCursorPlane(Output &output) {
  auto request = output.display->moveCursorRequest();
  request.setVisible(false);
  (void)co_await request.send();
}

void Screen::deliver(std::vector<Delivery> &deliveries) {
  auto focusing = false;
  for (const auto &delivery : deliveries) {
    // A window that lent the keyboard gets it back without an event of its own (Seat::lender).
    focusing = focusing || delivery.event.kind == desktop::compositor::Input::kFocused ||
               delivery.event.kind == desktop::compositor::Input::kUnfocused;
    if (((delivery.window == trusted_) || (delivery.window == lockWindow_)) &&
        !passTrusted(delivery.window, delivery.event)) {
      continue;
    }
    if (auto *service = windowFor(delivery.window)) {
      if (!delivery.event.time && inputTime_) {
        auto stamped = delivery.event;
        stamped.time = inputTime_;
        service->post(stamped);
      } else {
        service->post(delivery.event);
      }
      if (delivery.event.kind == desktop::compositor::Input::kUnfocused) {
        dismiss(delivery.window);
      }
    }
    if (delivery.event.kind == desktop::compositor::Input::kFocused) {
      activations_.settled(delivery.window);
      if (auto *entry = entryFor(delivery.window)) {
        entry->attention = false;
      }
    }
  }

  deliveries.clear();
  noteFocus();
  deliverInsertion();

  // Focus moves by delivering it, which need not draw anything, as when a window that has drawn
  // nothing yet is made. The output it moved to is the one a person is working on; showing a
  // workspace on an output makes that one current without moving focus there.
  if (focusing) {
    if (auto focused = seat_.focus()) {
      auto generation = workspaces_.generation();
      workspaces_.focus(outputOf(focused));
      if (workspaces_.generation() != generation) {
        answerWorkspaces();
      }
    }
    look();
    noticeCurrent();
  }
}

bool Screen::passTrusted(uint32_t window, const desktop::compositor::Event &event) {
  auto *entry = entryFor(window);
  if (!entry) {
    return true;
  }
  using desktop::compositor::Input;
  if (event.kind == Input::kKey) {
    return entry->trustedInput.passKey(event.code, event.action, monotonicNow());
  }
  if (event.kind == Input::kButton) {
    return entry->trustedInput.passButton(event.code, event.action, monotonicNow());
  }
  return true;
}

void Screen::pointer(uint8_t motion, int32_t x, int32_t y, uint16_t button, uint8_t action,
                     int32_t scrollVertical, int32_t scrollHorizontal,
                     desktop::compositor::ScrollPhase scrollPhase,
                     desktop::compositor::PointerSource source) {
  // Pointer interaction uses the destination's granted geometry, so make it stationary first.
  if (button || scrollVertical || scrollHorizontal) {
    for (auto &output : outputs_) {
      output->scene.settleWorkspace();
    }
  }
  if (button && !idle_.passButton(button, action)) {
    button = 0;
  }
  if (!idle_.passScroll()) {
    scrollVertical = 0;
    scrollHorizontal = 0;
  }

  // A press that takes focus from a window's menu is remembered, so the panel control that asks
  // for that menu, pressed, closes it rather than opening it again. See Compositor.currentMenu.
  auto before = seat_.focus();
  std::vector<Delivery> deliveries;
  auto gesture = seat_.pointer(motion, x, y, button, action, scrollVertical, scrollHorizontal,
                               deliveries, scrollPhase, source);

  // While a selection is drawn, the pointer is its alone.
  if (selecting_) {
    deliver(deliveries);
    followSelecting(button, action);
    recursor();
    if (seat_.placed()) {
      placeCursor();
      cursorChanged(false);
    }
    return;
  }

  // A drag that carried a window, released over nothing that took it, leaves where it was for a
  // window of its program to go, which its source hears with the end.
  if (gesture.dragEnded && dragCarries_ && !gesture.dropTarget) {
    uint32_t key = 0;
    Rectangle shown;
    if (auto place = carriedPlace(key, shown)) {
      auto number = placements_.keep(dragSession_, *place, monotonicNow());
      for (auto &delivery : deliveries) {
        if (delivery.event.kind == desktop::compositor::Input::kDragEnded) {
          delivery.event.placement = number;
        }
      }
    }
  }
  deliver(deliveries);

  // A drag's icon follows the pointer, and goes when the release ends it, its items to the window
  // it was dropped on, which reads them once it hears the drop.
  if (gesture.dragEnded) {
    endDrag(gesture.dropTarget);
  } else if (seat_.dragSource()) {
    moveDragIcon();
    followCarried();
  }
  if (button && action == static_cast<uint8_t>(::ButtonAction::PRESS)) {
    // The menu focus was in, through any of its submenus, unless focus is in it still.
    const Entry *menu = nullptr;
    for (auto window = before; window && !menu;) {
      const auto *entry = entryFor(window);
      menu = entry && entry->menu ? entry : nullptr;
      window = entry ? entry->popupOwner : 0;
    }
    auto focused = seat_.focus();
    auto kept = menu && (focused == menu->service->identifier() ||
                         ownsPopup(menu->service->identifier(), focused));
    menuDismissed_ = menu && !kept ? menu->popupOwner : 0;

    // A press on another output's desktop, where no window is, makes that output the one a person
    // is working on, as showing a workspace there does.
    if (!seat_.under()) {
      auto key = outputUnder(seat_.x(), seat_.y());
      if (key != workspaces_.current() && workspaces_.focus(key)) {
        focusOn(key, 0);
        answerWorkspaces();
      }
    }
  }

  // Update the frames first, so a press that also closes a window visibly lands on it.
  if (seat_.pointing() != drawn_) {
    drawn_ = seat_.pointing();
    redecorate();
  }

  if (gesture.attention && onGpu(outputAt(outputOf(gesture.attention)))) {
    sceneOf(gesture.attention).emphasize(gesture.attention, monotonicNow());
    wake();
  }

  // A drag reports an edge position in the pixels every output shares. The layout works in logical
  // units of its output's area and decides whether the edge is a movable divider.
  // A floating window's edges all move; a tiled window's move only where they are dividers.
  if (auto *home = gesture.dragged ? workspaces_.holding(gesture.window) : nullptr) {
    auto key = home->output;
    auto x = workspaceX(key, gesture.x);
    auto y = workspaceY(key, gesture.y);
    if (home->floating.holds(gesture.window)) {
      home->floating.stretch(gesture.window, gesture.grip, x, y);
      if (auto *entry = entryFor(gesture.window)) {
        entry->resized = true;
        entry->beside = false;
      }
    } else {
      home->layout.divide(gesture.window, gesture.grip, x, y);
    }
    arrange();
  }

  // Pressing a floating window brings it to the top, and so does pressing a modeless dialog, which
  // the press does not focus.
  auto raised = false;
  if (auto *home = workspaces_.holding(seat_.focus())) {
    raised = raise(home->floating, seat_.focus());
  }
  if (auto *home = workspaces_.holding(gesture.pressed)) {
    raised |= home->floating.raise(gesture.pressed);
  }
  if (raised) {
    arrange();
  }

  // A window dragged by its caption or tab. The Layout says where it would land, shown until the
  // release, which puts it there and focuses it. A floating window moves with the pointer, and
  // lands in the tree only on a stack's caption, so moving one across the stacks does not tile it.
  // Over the panel, a workspace's target is where it would go instead, sent there on the release.
  auto *home = gesture.moving || gesture.dropped ? workspaces_.holding(gesture.window) : nullptr;
  if (home) {
    // Over another output, a floating window goes to the workspace shown there as the pointer
    // crosses, and a tiled one lands in that workspace's tree. A dialog goes only with its parent.
    auto key = outputUnder(gesture.x, gesture.y);
    auto *over = workspaces_.shownOn(key);
    if (over == nullptr || isDialog(gesture.window)) {
      key = home->output;
      over = home;
    }
    if (over != home && home->floating.holds(gesture.window) && gesture.moving) {
      carryTo(gesture.window, *over);
      home = over;
    }
    auto reserved = static_cast<int32_t>(reservedOn(key));
    auto x = workspaceX(key, gesture.x);
    auto y = workspaceY(key, gesture.y);
    auto drop = over->layout.dropAt(gesture.window, x, y);
    auto floating = home->floating.holds(gesture.window);
    Rectangle sending;
    const auto *target = targetAt(key, gesture.window, x, y + reserved, sending);

    Rectangle hint;
    if (floating) {
      if (gesture.moving) {
        home->floating.move(gesture.window, workspaceX(key, gesture.left),
                            workspaceY(key, gesture.top));
        // A modeless dialog a person has moved stays where they put it.
        if (auto *entry = entryFor(gesture.window)) {
          entry->beside = false;
        }
        arrange();
      }
      if (drop.into && !isDialog(gesture.window)) {
        hint = drop.area;
      }
    } else if (drop.floats) {
      hint = floatAround(gesture.window, x, y);
    } else if (drop.beside) {
      hint = drop.area;
    }

    if (!gesture.dropped) {
      auto shown = target ? sending : hint.empty() ? Rectangle{} : onScreen(key, hint);
      this->hint(key, shown, onGpu(outputAt(key)) ? monotonicNow() : 0);
      holdOver(gesture.window, target ? target->workspace : 0);
    } else if (target) {
      spring_.release();
      this->hint(key, {}, 0);
      if (sendWindow(gesture.window, workspaces_.find(target->workspace), false) &&
          onGpu(outputAt(key))) {
        outputAt(key).scene.confirmDrop(sending, monotonicNow());
      }
    } else {
      spring_.release();
      this->hint(key, {}, 0);
      auto confirmed = false;
      if (!floating && drop.floats) {
        carryTo(gesture.window, *over);
        toFloating(gesture.window, hint);
        confirmed = true;
      } else if (drop.beside && (!floating || (drop.into && !isDialog(gesture.window)))) {
        carryTo(gesture.window, *over);
        toTiled(gesture.window, drop);
        confirmed = true;
      }
      if (confirmed && onGpu(outputAt(key))) {
        // The granted destination can differ from the preview when the tree is rearranged or a
        // floating rectangle is clamped. Confirm the actual placement, without keeping an image.
        auto area = over->areaOf(gesture.window);
        outputAt(key).scene.confirmDrop(onScreen(key, area), monotonicNow());
      }
    }
    wake();
  }

  // The pressed tab already has focus; showing it is what remains.
  if (auto *holding = workspaces_.holding(gesture.selected)) {
    holding->layout.select(gesture.selected);
    arrange(gesture.selected);
  }

  if (gesture.menu) {
    if (auto *entry = entryFor(gesture.window)) {
      entry->barAnchor = {};
    }
    if (auto *window = windowFor(gesture.window)) {
      desktop::compositor::Event event;
      event.kind = desktop::compositor::Input::kMenu;
      event.dismissedPopup = gesture.dismissedPopup;
      window->post(event);
    }
  }
  if (gesture.closed) {
    closeWindow(gesture.window);
  }
  if (gesture.fullScreen) {
    command(desktop::compositor::Command::kFullScreen, gesture.window);
  }
  if (gesture.floated) {
    command(desktop::compositor::Command::kFloat, gesture.window);
  }

  followTip(button || scrollVertical || scrollHorizontal);
  recursor();
  if (seat_.placed() && !seat_.relativeOwner()) {
    placeCursor();
    cursorChanged(false);
  }
}

void Screen::key(uint16_t code, uint8_t action) {
  // Before anything can keep the key, so Shift and Caps Lock are followed whatever they did.
  auto wasLocked = keymap_.capsLock();
  auto text = keymap_.key(code, action);
  if ((keymap_.capsLock() != wasLocked) && capsLocked_) {
    capsLocked_(keymap_.capsLock());
  }
  auto down = action != static_cast<uint8_t>(::KeyAction::RELEASE);
  switch (static_cast<::Key>(code)) {
  case ::Key::LEFT_SHIFT:
    leftShift_ = down;
    break;
  case ::Key::RIGHT_SHIFT:
    rightShift_ = down;
    break;
  case ::Key::LEFT_CONTROL:
    leftControl_ = down;
    break;
  case ::Key::RIGHT_CONTROL:
    rightControl_ = down;
    break;
  default:
    break;
  }
  {
    std::vector<Delivery> deliveries;
    seat_.dragModifiers(leftShift_ || rightShift_, leftControl_ || rightControl_, deliveries);
    deliver(deliveries);
  }
  if (!idle_.passKey(code, action)) {
    return;
  }

  // Escape ends a drag without a drop, or a screenshot's selection without a picture, and goes no
  // further. Its release does, so a window that saw it pressed before sees it let go.
  if (seat_.dragSource() && code == static_cast<uint16_t>(::Key::ESCAPE) && down) {
    cancelDrag();
    return;
  }
  if (selecting_ && code == static_cast<uint16_t>(::Key::ESCAPE) && down) {
    cancelSelecting();
    return;
  }

  auto up = code == static_cast<uint16_t>(::Key::BRIGHTNESS_UP);
  if (up || (code == static_cast<uint16_t>(::Key::BRIGHTNESS_DOWN))) {
    if ((action != static_cast<uint8_t>(::KeyAction::RELEASE)) && brightnessKey_) {
      brightnessKey_(up);
    }
    return;
  }

  up = code == static_cast<uint16_t>(::Key::VOLUME_UP);
  if (up || (code == static_cast<uint16_t>(::Key::VOLUME_DOWN))) {
    if ((action != static_cast<uint8_t>(::KeyAction::RELEASE)) && soundKey_) {
      soundKey_(up ? SoundKey::kVolumeUp : SoundKey::kVolumeDown);
    }
    return;
  }

  // Each mute toggles, so a held key does not repeat it.
  auto microphone = code == static_cast<uint16_t>(::Key::MICROPHONE_MUTE);
  if (microphone || (code == static_cast<uint16_t>(::Key::VOLUME_MUTE))) {
    if ((action == static_cast<uint8_t>(::KeyAction::PRESS)) && soundKey_) {
      soundKey_(microphone ? SoundKey::kMicrophoneMute : SoundKey::kMute);
    }
    return;
  }

  // So does each media key, whose repeats and releases no program needs.
  auto media = [code]() -> std::optional<::MediaKey> {
    switch (static_cast<::Key>(code)) {
    case ::Key::MEDIA_PLAY_PAUSE:
      return ::MediaKey::PLAY_PAUSE;
    case ::Key::MEDIA_NEXT:
      return ::MediaKey::NEXT;
    case ::Key::MEDIA_PREVIOUS:
      return ::MediaKey::PREVIOUS;
    case ::Key::MEDIA_STOP:
      return ::MediaKey::STOP;
    default:
      return std::nullopt;
    }
  }();
  if (media) {
    if (action == static_cast<uint8_t>(::KeyAction::PRESS)) {
      pressMediaKey(*media);
    }
    return;
  }

  // A locked session has no shortcuts: every key goes to the lock screen, if one is open.
  auto captured = seat_.keyboardOwner() != 0 && seat_.keyboardOwner() == seat_.focus();
  auto pointing = seat_.relativeOwner() != 0 && seat_.relativeOwner() == seat_.focus();
  auto shortcut = shortcuts_.take(code, action, captured, pointing);
  followGuide();
  if (!shortcut.pass && !locked_) {
    if (shortcut.command == desktop::compositor::Command::kChord) {
      giveChord(code, action, text);
    } else {
      command(shortcut.command, shortcut.argument);
    }
    return;
  }

  std::vector<Delivery> deliveries;
  seat_.key(code, action, text, deliveries);
  deliver(deliveries);
}

void Screen::giveChord(uint16_t code, uint8_t action, std::string_view text) {
  // The panel has no use for one, and would take Super+W as asking it to close.
  auto *window = windowFor(seat_.focus());
  if (!window || text.empty() || isPanel(seat_.focus())) {
    return;
  }
  desktop::compositor::Event event;
  event.kind = desktop::compositor::Input::kChord;
  event.code = code;
  event.action = action;
  event.text = text;
  event.shift = leftShift_ || rightShift_;
  window->post(event);
}

void Screen::command(desktop::compositor::Command command, uint32_t argument) {
  using desktop::compositor::Command;
  using desktop::compositor::Side;

  auto sideOf = [](Command command) {
    switch (command) {
    case Command::kMoveLeft:
    case Command::kFocusLeft:
    case Command::kWorkspaceToLeft:
      return Side::kLeft;
    case Command::kMoveRight:
    case Command::kFocusRight:
    case Command::kWorkspaceToRight:
      return Side::kRight;
    case Command::kMoveUp:
    case Command::kFocusUp:
    case Command::kWorkspaceToUp:
      return Side::kTop;
    default:
      return Side::kBottom;
    }
  };

  // What acts on the focused window acts in its workspace, which is shown on its output.
  auto focused = seat_.focus();
  auto *home = workspaces_.holding(focused);
  auto &layout = home ? home->layout : this->layout();
  switch (command) {
  case Command::kReleaseCapture: {
    std::vector<Delivery> deliveries;
    seat_.releasePointer(deliveries);
    seat_.releaseKeyboard(deliveries);
    deliver(deliveries);
    recursor();
    return;
  }
  case Command::kNone:
  case Command::kChord: // Carried out by giveChord.
    return;
  case Command::kLock:
    lockSession();
    return;

  case Command::kCopy:
  case Command::kCut:
  case Command::kPaste:
  case Command::kSelectAll:
  case Command::kPlumb:
    if (auto *window = windowFor(focused)) {
      desktop::compositor::Event event;
      event.kind = command == Command::kCopy        ? desktop::compositor::Input::kCopy
                   : command == Command::kCut       ? desktop::compositor::Input::kCut
                   : command == Command::kPaste     ? desktop::compositor::Input::kPaste
                   : command == Command::kSelectAll ? desktop::compositor::Input::kSelectAll
                                                    : desktop::compositor::Input::kPlumb;
      window->post(event);
    }
    return;

  case Command::kClose:
    // The panel has the focus when no window is open, and the desktop is no use without it. What it
    // opens, such as the launcher, has focus of its own and closes.
    if (!isPanel(focused)) {
      closeWindow(focused);
    }
    return;

  case Command::kNextTab:
  case Command::kPreviousTab: {
    auto next = layout.neighbor(focused, command == Command::kNextTab);
    if (next == 0 || next == focused) {
      return;
    }

    home->fullScreen(0);
    layout.select(next);
    arrange(next);
    focus(next);
    return;
  }

  case Command::kMoveLeft:
  case Command::kMoveRight:
  case Command::kMoveUp:
  case Command::kMoveDown:
    // The window keeps focus: it is shown wherever it went. Past its output's edge, it goes to the
    // output beside.
    if (layout.move(focused, sideOf(command))) {
      home->fullScreen(0);
      arrange(focused, Motion::kEase);
    } else {
      moveAcross(focused, sideOf(command));
    }
    return;

  case Command::kFocusLeft:
  case Command::kFocusRight:
  case Command::kFocusUp:
  case Command::kFocusDown: {
    // The stack across may be hidden by fullscreen; focus() restores the workspace first. Past the
    // output's edge, it is the output beside's.
    auto across = layout.adjacent(focused, sideOf(command));
    if (across == 0) {
      focusAcross(focused, sideOf(command));
      return;
    }

    focus(across);
    return;
  }

  case Command::kFullScreen: {
    focused = argument ? argument : focused;
    auto *holding = workspaces_.holding(focused);
    auto &workspace = holding ? *holding : workspaces_.shown();
    if (auto target = workspace.fullScreen()) {
      present(target, false);
      focus(target);
      return;
    }
    const auto *entry = entryFor(focused);
    if (!workspace.holds(focused) || !entry || entry->parent || entry->popupOwner) {
      return;
    }
    present(focused, true);
    focus(focused);
    return;
  }

  case Command::kLauncher:
    tellPanel(desktop::compositor::Input::kLauncher);
    return;

  case Command::kClipboard:
    tellPanel(desktop::compositor::Input::kClipboard);
    return;

  case Command::kEmoji:
    tellPanel(desktop::compositor::Input::kEmoji);
    return;

  case Command::kHints:
    tellPanel(desktop::compositor::Input::kHints);
    return;

  case Command::kStatus:
    tellPanel(desktop::compositor::Input::kStatus);
    return;

  case Command::kScreenshotScreen:
    tellPanel(desktop::compositor::Input::kScreenshotScreen);
    return;

  case Command::kScreenshotWindow:
    tellPanel(desktop::compositor::Input::kScreenshotWindow);
    return;

  case Command::kScreenshotSelection:
    tellPanel(desktop::compositor::Input::kScreenshotSelection);
    return;

  // To the window whose caption is active: a popup's owner, so Super+M closes the menu it shows.
  case Command::kMenu:
  case Command::kSettings:
    if (auto *entry = entryFor(seat_.active()); entry && command == Command::kMenu) {
      entry->barAnchor = {};
    }
    if (auto *window = windowFor(seat_.active())) {
      desktop::compositor::Event event;
      event.kind = command == Command::kMenu ? desktop::compositor::Input::kMenu
                                             : desktop::compositor::Input::kSettings;
      window->post(event);
    }
    return;

  case Command::kFloat: {
    // A floating window joins the stack under its middle as a tab; a tiled one floats over the
    // middle of its stack. A dialog always floats over its parent. A float button names its own
    // tab's window, which need not be the focused one.
    focused = argument ? argument : focused;
    if (const auto *entry = entryFor(focused); entry && entry->parent) {
      return;
    }
    auto *holding = workspaces_.holding(focused);
    if (holding && holding->floating.holds(focused)) {
      // The middle of the part on the screen, since the window may be partly past its edges.
      auto area = holding->floating.areaOf(focused).meet(
          {0, 0, holding->layout.width(), holding->layout.height()});
      desktop::compositor::Drop drop;
      drop.beside = holding->layout.at(area.x + static_cast<int32_t>(area.width / 2),
                                       area.y + static_cast<int32_t>(area.height / 2));
      drop.into = true;
      toTiled(focused, drop);
    } else if (holding && holding->layout.holds(focused)) {
      auto area = holding->layout.areaOf(focused);
      auto around = floatAround(focused, area.x + static_cast<int32_t>(area.width / 2), 0);
      around.y = area.y + static_cast<int32_t>(
                              area.height > around.height ? (area.height - around.height) / 2 : 0);
      toFloating(focused, around);
    }
    return;
  }

  // The position after the last makes a workspace, so a window can be sent to a new one.
  case Command::kShowWorkspace:
    if (argument == workspaces_.count()) {
      createWorkspace({});
    }
    showWorkspace(argument);
    return;

  case Command::kSendToWorkspace:
    if (!workspaces_.holding(focused) || isPanel(rootOf(focused))) {
      return;
    }
    if (argument == workspaces_.count()) {
      createWorkspace({});
    }
    sendWindow(focused, argument, false);
    return;

  case Command::kPreviousWorkspace:
  case Command::kNextWorkspace:
  case Command::kCarryToPreviousWorkspace:
  case Command::kCarryToNextWorkspace: {
    // The workspace before or after the one shown among the current output's.
    auto forward = command == Command::kNextWorkspace || command == Command::kCarryToNextWorkspace;
    auto position = workspaceBeside(forward);
    if (!position) {
      return;
    }
    if (command == Command::kPreviousWorkspace || command == Command::kNextWorkspace) {
      showWorkspace(*position);
    } else if (!sendWindow(focused, *position, true)) {
      showWorkspace(*position);
    }
    return;
  }

  case Command::kNewWorkspace:
    showWorkspace(createWorkspace({}));
    return;

  case Command::kDeleteWorkspace:
    deleteWorkspace(workspaces_.position());
    return;

  case Command::kWorkspaceToLeft:
  case Command::kWorkspaceToRight:
  case Command::kWorkspaceToUp:
  case Command::kWorkspaceToDown:
    workspaceAcross(sideOf(command));
    return;
  }
}

std::optional<uint32_t> Screen::outputBeside(uint32_t key, desktop::compositor::Side side) const {
  using desktop::compositor::Side;
  auto from = sharedArea(outputAt(key));
  auto fromRight = int64_t{from.x} + from.width;
  auto fromBottom = int64_t{from.y} + from.height;
  std::optional<uint32_t> found;
  int64_t most = 0;
  for (auto other : workspaces_.outputs()) {
    if (other == key) {
      continue;
    }
    auto to = sharedArea(outputAt(other));
    auto toRight = int64_t{to.x} + to.width;
    auto toBottom = int64_t{to.y} + to.height;
    auto horizontal = side == Side::kLeft || side == Side::kRight;
    auto touches = side == Side::kLeft    ? toRight == from.x
                   : side == Side::kRight ? to.x == fromRight
                   : side == Side::kTop   ? toBottom == from.y
                                          : to.y == fromBottom;
    auto shared = horizontal ? std::min(fromBottom, toBottom) - std::max<int64_t>(from.y, to.y)
                             : std::min(fromRight, toRight) - std::max<int64_t>(from.x, to.x);
    if (touches && shared > most) {
      most = shared;
      found = other;
    }
  }
  return found;
}

uint32_t Screen::windowFacing(uint32_t key, desktop::compositor::Side side, uint32_t window) {
  using desktop::compositor::Side;
  const auto *entry = entryFor(window);
  if (entry == nullptr || entry->content.empty()) {
    return 0;
  }
  auto output = sharedArea(outputAt(key));
  auto right = static_cast<int32_t>(output.x + output.width) - 1;
  auto bottom = static_cast<int32_t>(output.y + output.height) - 1;
  auto middleX = static_cast<int32_t>(entry->content.x + entry->content.width / 2);
  auto middleY = static_cast<int32_t>(entry->content.y + entry->content.height / 2);
  auto x = side == Side::kRight  ? static_cast<int32_t>(output.x)
           : side == Side::kLeft ? right
                                 : std::clamp(middleX, static_cast<int32_t>(output.x), right);
  auto y = side == Side::kBottom ? static_cast<int32_t>(output.y)
           : side == Side::kTop  ? bottom
                                 : std::clamp(middleY, static_cast<int32_t>(output.y), bottom);
  return workspaces_.shownOn(key)->layout.at(workspaceX(key, x), workspaceY(key, y));
}

void Screen::focusAcross(uint32_t window, desktop::compositor::Side side) {
  const auto *home = workspaces_.holding(window);
  auto to = outputBeside(home ? home->output : workspaces_.current(), side);
  if (!to) {
    return;
  }
  auto &there = *workspaces_.shownOn(*to);
  auto next = there.fullScreen();
  if (!next) {
    next = windowFacing(*to, side, window);
  }
  if (!next) {
    next = focusIn(there);
  }
  if (workspaces_.focus(*to)) {
    answerWorkspaces();
  }
  focusOn(*to, next);
  wake();
}

void Screen::moveAcross(uint32_t window, desktop::compositor::Side side) {
  auto root = rootOf(window);
  const auto *home = workspaces_.holding(root);
  if (home == nullptr || isPanel(root)) {
    return;
  }
  auto to = outputBeside(home->output, side);
  if (!to) {
    return;
  }
  // Into the stack across the edge, as a window moves into the stack across from it on one output:
  // a tiled window joins the stack a workspace focuses.
  auto &there = *workspaces_.shownOn(*to);
  if (auto facing = windowFacing(*to, side, root)) {
    there.focus = facing;
  }
  sendWindow(root, workspaces_.find(there.identifier), true);
}

void Screen::workspaceAcross(desktop::compositor::Side side) {
  if (auto to = outputBeside(workspaces_.current(), side)) {
    (void)moveWorkspace(workspaces_.position(), outputAt(*to).identifier);
  }
}

bool Screen::placeOutput(uint32_t identifier, int32_t x, int32_t y) {
  namespace arrangement = desktop::compositor::arrangement;
  const auto *placing = outputFor(identifier);
  if (!placing || !inUse(keyOf(*placing))) {
    return false;
  }
  auto moving = keyOf(*placing);
  // From logical units, rounded toward negative infinity, since a display can be dragged past the
  // others' left or top.
  auto shared = [this](int32_t logical) {
    auto product = int64_t{logical} * scale_;
    auto divisor = int64_t{desktop::compositor::kUnitScale};
    return (product >= 0 ? product : product - divisor + 1) / divisor;
  };

  // The others where they are, then this one where it is wanted, so it is the one that gives way.
  std::vector<uint32_t> keys;
  std::vector<arrangement::Display> displays;
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    if (inUse(key) && key != moving) {
      auto area = sharedArea(outputAt(key));
      keys.push_back(key);
      displays.push_back({area.width, area.height, arrangement::Spot{area.x, area.y}});
    }
  }
  auto area = sharedArea(*placing);
  keys.push_back(moving);
  displays.push_back({area.width, area.height, arrangement::Spot{shared(x), shared(y)}});

  // Lined up with another's edges or middle within a few units, as a person dragging means to.
  constexpr uint32_t kSnap = 16;
  auto spots = arrangement::arrange(displays, desktop::compositor::pixelsFor(kSnap, scale_));
  for (size_t index = 0; index < keys.size(); ++index) {
    workspaces_.place(
        keys[index],
        {desktop::compositor::logicalFor(static_cast<uint32_t>(spots[index].x), scale_),
         desktop::compositor::logicalFor(static_cast<uint32_t>(spots[index].y), scale_)});
  }
  desktop::base::logInfo("Output %u (%s) is placed at %lld,%lld.", identifier,
                         placing->connector.c_str(), static_cast<long long>(spots.back().x),
                         static_cast<long long>(spots.back().y));
  arrangeOutputs();
  arrange();
  wake();
  return true;
}

bool Screen::moveWorkspace(size_t position, uint32_t identifier) {
  const auto *output = outputFor(identifier);
  if ((position >= workspaces_.count()) || !output || !inUse(keyOf(*output))) {
    return false;
  }
  auto to = keyOf(*output);
  auto &moving = workspaces_.at(position);
  auto from = moving.output;
  if (from == to) {
    return true;
  }
  auto shown = workspaces_.shownOn(from) == &moving;
  auto focused = seat_.focus();
  if (moving.holds(focused)) {
    moving.focus = focused;
  }
  for (auto key : {from, to}) {
    outputAt(key).scene.settleEffects();
  }
  hint(0, {}, 0);
  workspaces_.move(position, to);
  gatherPanelDialogs();
  // A workspace not shown goes on waiting on the other output; one shown takes the focus there.
  if (shown) {
    auto next = focusIn(workspaces_.at(position));
    arrange(next);
    focusOn(to, next);
  } else {
    arrange();
  }
  answerWorkspaces();
  wake();
  return true;
}

void Screen::carryTo(uint32_t window, desktop::compositor::Workspace &to) {
  auto root = rootOf(window);
  const auto *from = workspaces_.holding(root);
  if (from == nullptr || from == &to || isPanel(root)) {
    return;
  }
  auto position = workspaces_.find(to.identifier);
  uint32_t successor = 0;
  workspaces_.send(root, position, successor);
  for (const auto &entry : windows_) {
    auto identifier = entry.service->identifier();
    if (identifier != root && rootOf(identifier) == root) {
      workspaces_.send(identifier, position, successor);
    }
  }
  if (workspaces_.focus(to.output)) {
    answerWorkspaces();
  }
}

void Screen::gatherPanelDialogs() {
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    auto panel = panelOn(key);
    auto *shown = panel ? workspaces_.shownOn(key) : nullptr;
    if (shown == nullptr) {
      continue;
    }
    auto position = workspaces_.find(shown->identifier);
    auto remembered = shown->focus;
    for (const auto &entry : windows_) {
      auto identifier = entry.service->identifier();
      if (entry.parent && rootOf(identifier) == panel && !shown->holds(identifier)) {
        uint32_t successor = 0;
        workspaces_.send(identifier, position, successor);
      }
    }
    shown->focus = remembered;
  }
}

uint32_t Screen::rootOf(uint32_t window) {
  // Bounded by the number of windows, so a cycle, which createWindow cannot make, cannot hang it.
  for (size_t steps = 0; steps < windows_.size(); ++steps) {
    const auto *entry = entryFor(window);
    if (entry == nullptr || entry->parent == 0 || entryFor(entry->parent) == nullptr) {
      break;
    }
    window = entry->parent;
  }
  return window;
}

uint32_t Screen::focusIn(desktop::compositor::Workspace &workspace) {
  if (auto fullscreen = workspace.fullScreen()) {
    return fullscreen;
  }
  if (workspace.holds(workspace.focus)) {
    return workspace.focus;
  }
  if (auto floating = workspace.floating.order(); !floating.empty()) {
    return floating.back();
  }
  auto stacks = workspace.layout.order();
  return stacks.empty() ? 0 : stacks.back();
}

std::optional<size_t> Screen::workspaceBeside(bool forward) const {
  auto position = workspaces_.position();
  const auto &all = workspaces_.all();
  do {
    if (forward ? position + 1 >= all.size() : position == 0) {
      return std::nullopt;
    }
    position = forward ? position + 1 : position - 1;
  } while (all[position].output != workspaces_.current());
  return position;
}

Rectangle Screen::workspaceAreaOn(uint32_t key) {
  const auto &output = outputAt(key);
  const auto &whole = output.scene.output();
  auto top = std::min(desktop::compositor::pixelsFor(reservedOn(key), output.scale), whole.height);
  return {0, static_cast<int32_t>(top), whole.width, whole.height - top};
}

sk_sp<SkImage> Screen::captureWorkspace(Output &output, const Rectangle &area,
                                        const std::function<void(SkCanvas &)> &paint) {
  bool failed = false;
  refreshMirrors(output);
  auto image = output.gpu->snapshotWorkspace(paint, area, failed);
  output.snapshotPass = output.nextPass;
  if (failed) {
    fallBack(output, "the workspace snapshot could not be submitted");
  }
  return image;
}

sk_sp<SkImage> Screen::pictureOf(uint32_t key, desktop::compositor::Workspace &workspace) {
  auto &output = outputAt(key);
  std::vector<Scene::Unshown> hidden;
  for (auto &entry : windows_) {
    auto identifier = entry.service->identifier();
    if (entry.gone() || entry.withdrawn || entry.hidden || (entry.placedOn != key) ||
        !(workspace.floating.holds(identifier) || workspace.layout.shown(identifier))) {
      continue;
    }
    if (entry.asleep) {
      blank(entry);
    }
    hidden.push_back({identifier, entry.ownFrame, entry.ownContent, entry.surface});
  }
  // The tiles are beneath the floating windows, which are in the order they were raised.
  auto order = workspace.floating.order();
  std::ranges::stable_sort(hidden, {}, [&order](const Scene::Unshown &each) {
    auto found = std::ranges::find(order, each.window);
    return found == order.end() ? 0 : 1 + (found - order.begin());
  });
  auto area = workspaceAreaOn(key);
  return captureWorkspace(
      output, area, [&](SkCanvas &canvas) { output.scene.paintHidden(canvas, area, hidden); });
}

void Screen::swipe(desktop::compositor::SwipePhase phase, double travel, double speed) {
  using desktop::compositor::SwipePhase;
  if (phase == SwipePhase::kBegan) {
    swipe_.reset();
    auto key = workspaces_.current();
    auto &output = outputAt(key);
    auto *shown = workspaces_.shownOn(key);
    if (locked_ || !shown) {
      return;
    }
    // Followed from wherever an earlier slide has the workspace now.
    auto follows = onGpu(output) && !output.dark && !shown->fullScreen();
    auto area = workspaceAreaOn(key);
    if (follows) {
      output.scene.advance(monotonicNow());
      output.scene.holdWorkspace(output.scene.workspacePosition(), area);
      follows = output.scene.sliding();
    }
    auto beside = [&](bool after) {
      Swipe::Beside side;
      if (auto position = workspaceBeside(after)) {
        const auto &workspace = workspaces_.at(*position);
        side.workspace = workspace.identifier;
        side.steps = !follows || workspace.fullScreen();
      }
      return side;
    };
    auto before = beside(false), after = beside(true);
    swipe_ = Swipe{key,
                   area,
                   follows,
                   before,
                   after,
                   {follows ? output.scene.workspacePosition() : 0,
                    before.workspace && !before.steps, after.workspace && !after.steps}};
    return;
  }
  if (!swipe_ || phase == SwipePhase::kNone) {
    return;
  }

  // The scene settled meanwhile, as a click or a window going fullscreen has it do, or the output
  // went: the workspace is in its place, and these fingers move it no more.
  auto &output = outputAt(swipe_->output);
  if (swipe_->follows && !output.scene.sliding()) {
    swipe_.reset();
    return;
  }
  auto show = [this](uint32_t workspace, std::optional<Swiped> swiped) {
    if (auto position = workspaces_.find(workspace); position < workspaces_.count()) {
      showWorkspace(position, swiped);
    }
  };

  if (phase == SwipePhase::kChanged) {
    if (const auto &toward = travel > 0 ? swipe_->after : swipe_->before;
        toward.steps && std::abs(travel) >= kSwipeStep) {
      auto workspace = *toward.workspace;
      swipe_.reset();
      output.scene.settleWorkspace();
      show(workspace, std::nullopt);
      return;
    }
    if (!swipe_->follows) {
      return;
    }
    auto position = static_cast<float>(swipe_->motion.moved(travel));
    // Pictured once it is first to be seen, and again for each swipe, since what was beside the
    // workspace may be a slide that was interrupted.
    if (auto &beside = position > 0 ? swipe_->after : swipe_->before;
        position != 0 && beside.workspace && !beside.steps &&
        !std::exchange(beside.pictured, true)) {
      if (auto at = workspaces_.find(*beside.workspace); at < workspaces_.count()) {
        output.scene.setBeside(position > 0, pictureOf(swipe_->output, workspaces_.at(at)));
      }
    }
    output.scene.holdWorkspace(position, swipe_->area);
    wake(output);
    return;
  }

  auto ended = std::exchange(swipe_, std::nullopt);
  if (!ended->follows) {
    return;
  }
  desktop::compositor::WorkspaceSwipe::Settling settling;
  if (phase == SwipePhase::kEnded) {
    settling = ended->motion.lifted(travel, speed);
  }
  auto position = output.scene.workspacePosition();
  if (settling.step) {
    show(settling.step > 0 ? *ended->after.workspace : *ended->before.workspace,
         Swiped{static_cast<float>(settling.step) * position, settling.duration});
  } else {
    output.scene.releaseWorkspace(monotonicNow(), settling.duration);
    wake(output);
  }
}

bool Screen::showWorkspace(size_t position) { return showWorkspace(position, std::nullopt); }

bool Screen::showWorkspace(size_t position, std::optional<Swiped> swiped) {
  if (position >= workspaces_.count()) {
    return false;
  }
  swipe_.reset();
  if (position == workspaces_.position()) {
    return true;
  }

  // Shown on its own output, leaving the others as they are. One already shown there, on another
  // output than the current one, only takes focus; the pointer stays where it is.
  auto key = workspaces_.at(position).output;
  auto &output = outputAt(key);
  auto &leaving = *workspaces_.shownOn(key);
  if (&leaving == &workspaces_.at(position)) {
    workspaces_.show(position);
    auto next = focusIn(leaving);
    arrange(next);
    focusOn(key, next);
    answerWorkspaces();
    wake();
    return true;
  }

  auto changingFullScreen = leaving.fullScreen() || workspaces_.at(position).fullScreen();
  if (changingFullScreen) {
    output.scene.settleEffects();
  }
  auto forward = position > workspaces_.find(leaving.identifier);
  auto gpu = onGpu(output);
  auto now = gpu ? monotonicNow() : 0;
  auto area = workspaceAreaOn(key);
  // After a swipe toward it, the workspace goes on from where the fingers left it, beside the one
  // leaving as that is at rest. Otherwise it follows whatever the output shows, an interrupted
  // slide included.
  auto covered = swiped ? std::max(swiped->covered, 0.0f) : 0;
  sk_sp<SkImage> outgoing;
  if (gpu && !output.dark && !changingFullScreen) {
    output.scene.advance(now);
    outgoing = captureWorkspace(output, area, [&](SkCanvas &canvas) {
      output.scene.paintWorkspace(canvas, area, covered > 0);
    });
  }

  if (leaving.holds(seat_.focus())) {
    leaving.focus = seat_.focus();
  }
  workspaces_.show(position);
  auto &shown = workspaces_.shown();

  // The panel's dialogs follow on the panel's output, without taking the focus the workspace had.
  if (key == primaryKey()) {
    gatherPanelDialogs();
  }

  // A drag in progress ends, since its window is no longer on screen; see Seat::place.
  hint(key, {}, 0);
  auto next = focusIn(shown);
  arrange(next);
  focusOn(key, next);
  output.scene.slideWorkspace(std::move(outgoing), area, forward, now, covered,
                              swiped ? swiped->duration : Scene::kWorkspaceDuration);
  answerWorkspaces();
  wake();
  return true;
}

void Screen::focusOn(uint32_t key, uint32_t window) {
  if (window) {
    focus(window);
    return;
  }
  // Typing follows a person to the output they moved to, even with nothing there to type at, so
  // focus another output's window keeps is taken away; a launcher opened next gives it back to
  // nothing rather than to that window, which would make its output current again.
  if (auto focused = seat_.focus(); focused && outputOf(focused) != key) {
    std::vector<Delivery> deliveries;
    seat_.focusOn(0, deliveries);
    deliver(deliveries);
    recursor();
    redecorate();
  }
}

bool Screen::sendWindow(uint32_t window, size_t position, bool follow) {
  auto root = rootOf(window);
  const auto *from = workspaces_.holding(root);
  if (from == nullptr || position >= workspaces_.count() || from == &workspaces_.all()[position]) {
    return false;
  }
  auto key = from->output;

  // The root first, so it is the one placed beside the focus there, then its dialogs.
  uint32_t successor = 0;
  workspaces_.send(root, position, successor);
  for (const auto &entry : windows_) {
    auto identifier = entry.service->identifier();
    if (identifier != root && rootOf(identifier) == root) {
      uint32_t ignored = 0;
      workspaces_.send(identifier, position, ignored);
    }
  }
  workspaces_.at(position).focus = root;

  if (follow) {
    showWorkspace(position);
    return true;
  }

  // What the window left behind takes focus: the tab its stack now shows, or else what its output
  // shows would focus.
  if (!successor || !visible(successor)) {
    successor = focusIn(*workspaces_.shownOn(key));
  }
  arrange(successor, Motion::kEase);
  if (successor) {
    focus(successor);
  }
  wake();
  return true;
}

size_t Screen::createWorkspace(std::string_view name) {
  auto position = workspaces_.create(name);
  if (position < workspaces_.count()) {
    answerWorkspaces();
  }
  return position;
}

bool Screen::renameWorkspace(size_t position, std::string_view name) {
  if (!workspaces_.rename(position, name)) {
    return false;
  }
  answerWorkspaces();
  return true;
}

bool Screen::deleteWorkspace(size_t position) {
  auto focused = seat_.focus();
  auto key = position < workspaces_.count() ? workspaces_.at(position).output : 0;
  if (!workspaces_.erase(position)) {
    return false;
  }

  auto &output = outputAt(key);
  output.scene.settleWorkspace();
  // The windows a lent one gave back went by themselves.
  gatherDialogs();
  // The windows that came over join the stack focused there as tabs. The one being typed at, if it
  // came, stays shown rather than hiding behind the newest of them.
  if (auto *home = workspaces_.holding(focused); home && home->layout.holds(focused)) {
    home->layout.select(focused);
  }
  auto next = visible(focused) ? focused : focusIn(*workspaces_.shownOn(key));
  arrange(next);
  if (next) {
    focus(next);
  }
  answerWorkspaces();
  wake();
  return true;
}

bool Screen::resetWorkspace(size_t position) {
  if (!workspaces_.reset(position)) {
    return false;
  }
  for (auto &entry : windows_) {
    if (entry.asleep && workspaces_.at(position).holds(entry.service->identifier())) {
      (void)closeAsleep(entry.service->identifier());
    }
  }
  outputAt(workspaces_.at(position).output).scene.settleWorkspace();
  arrange();
  return true;
}

void Screen::workspaces(desktop::rpc::Compositor::WorkspacesContext context) {
  auto since = context.params().getSince();
  workspacesWaits_.push_back({std::move(context), since});
  answerWorkspaces();
}

namespace {
// A characterization as Compositor.outputs reports it, with its coverage of sRGB and Display P3.
void reportColor(::DisplayColor::Builder reported,
                 const desktop::display::color::Characterization &color) {
  using desktop::display::color::Named;
  using desktop::display::color::Source;
  switch (color.source) {
  case Source::kNothing:
    reported.setSource(::DisplayColor::Source::NOTHING);
    break;
  case Source::kEmulated:
    reported.setSource(::DisplayColor::Source::EMULATED);
    break;
  case Source::kChosen:
    reported.setSource(::DisplayColor::Source::CHOSEN);
    break;
  case Source::kEdidSrgb:
    reported.setSource(::DisplayColor::Source::EDID_SRGB);
    break;
  case Source::kEdidNearSrgb:
    reported.setSource(::DisplayColor::Source::EDID_NEAR_SRGB);
    break;
  case Source::kEdidUnusable:
    reported.setSource(::DisplayColor::Source::EDID_UNUSABLE);
    break;
  case Source::kEdid:
    reported.setSource(::DisplayColor::Source::EDID);
    break;
  case Source::kProfile:
    reported.setSource(::DisplayColor::Source::PROFILE);
    break;
  }
  auto space = ::ColorPrimaries::CUSTOM;
  if (color.named) {
    switch (*color.named) {
    case Named::kSrgb:
      space = ::ColorPrimaries::SRGB;
      break;
    case Named::kDisplayP3:
      space = ::ColorPrimaries::DISPLAY_P3;
      break;
    case Named::kAdobeRgb:
      space = ::ColorPrimaries::ADOBE_RGB;
      break;
    case Named::kBt2020:
      space = ::ColorPrimaries::BT2020;
      break;
    }
  }
  reported.setSpace(space);
  auto chromaticities = reported.initChromaticities();
  auto set = [](::Chromaticity::Builder point, desktop::display::color::Point at) {
    point.setX(static_cast<float>(at.x));
    point.setY(static_cast<float>(at.y));
  };
  set(chromaticities.initRed(), color.primaries.red);
  set(chromaticities.initGreen(), color.primaries.green);
  set(chromaticities.initBlue(), color.primaries.blue);
  set(chromaticities.initWhite(), color.primaries.white);
  auto thousandths = [&](const desktop::display::color::Primaries &of) {
    return static_cast<uint16_t>(
        std::lround(desktop::display::color::coverage(color.primaries, of) * 1000));
  };
  reported.setSrgbCoverage(thousandths(desktop::display::color::kSrgb));
  reported.setDisplayP3Coverage(thousandths(desktop::display::color::kDisplayP3));
}
} // namespace

void Screen::outputs(desktop::rpc::Compositor::OutputsContext context) {
  auto since = context.params().getSince();
  outputsWaits_.push_back({std::move(context), since});
  // Answered with what was noticed last.
  auto generation = outputsGeneration_;
  std::erase_if(outputsWaits_, [this, generation](OutputsWait &wait) {
    if (wait.since == generation) {
      return false;
    }
    auto results = wait.context.results();
    auto list = results.initOutputs(static_cast<unsigned>(outputUses_.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      const auto &use = outputUses_[index];
      list[index].setIdentifier(use.identifier);
      list[index].setConnector(use.connector.c_str());
      list[index].setIdentity(use.identity.c_str());
      list[index].setName(use.name.c_str());
      list[index].setBuiltIn(use.builtIn);
      list[index].setInUse(use.inUse);
      list[index].setX(use.area.x);
      list[index].setY(use.area.y);
      list[index].setWidth(use.area.width);
      list[index].setHeight(use.area.height);
      list[index].setScale(use.scale);
      list[index].setPixelWidth(use.pixelWidth);
      list[index].setPixelHeight(use.pixelHeight);
      list[index].setRefreshMillihertz(use.refreshMillihertz);
      list[index].setSlowestRefreshMillihertz(use.slowestRefreshMillihertz);
      list[index].setVariableRefresh(use.variableRefresh);
      list[index].setCameraLeft(use.cameraLeft);
      list[index].setCameraWidth(use.cameraWidth);
      auto modes = list[index].initModes(static_cast<unsigned>(use.modes.size()));
      for (unsigned at = 0; at < modes.size(); ++at) {
        modes[at].setWidth(use.modes[at].width);
        modes[at].setHeight(use.modes[at].height);
        modes[at].setRefreshMillihertz(use.modes[at].refreshMillihertz);
        modes[at].setSubsampled(use.modes[at].subsampled);
        modes[at].setHdr(use.modes[at].hdr);
      }
      reportColor(list[index].initColor(), use.color);
      list[index].setWidthMillimeters(use.widthMillimeters);
      list[index].setHeightMillimeters(use.heightMillimeters);
      auto scales = list[index].initScales(static_cast<unsigned>(use.scales.size()));
      for (unsigned at = 0; at < scales.size(); ++at) {
        scales.set(at, use.scales[at]);
      }
      auto hdr = list[index].initHdr();
      hdr.setOffered(use.hdrOffered);
      hdr.setOn(use.hdrOn);
      hdr.setWhite(static_cast<float>(use.hdrRange.white));
      hdr.setPeak(static_cast<float>(use.hdrRange.peak));
    }
    results.setGeneration(generation);
    wait.context.reply();
    return true;
  });
}

uint64_t Screen::addPointer(PointerUse use) {
  auto key = nextPointer_++;
  pointerUses_.emplace_back(key, std::move(use));
  ++pointersGeneration_;
  for (auto &wait : std::exchange(pointersWaits_, {})) {
    pointers(std::move(wait.context));
  }
  return key;
}

void Screen::removePointer(uint64_t key) {
  std::erase_if(pointerUses_, [key](const auto &entry) { return entry.first == key; });
  ++pointersGeneration_;
  for (auto &wait : std::exchange(pointersWaits_, {})) {
    pointers(std::move(wait.context));
  }
}

void Screen::pointers(desktop::rpc::Compositor::PointersContext context) {
  auto since = context.params().getSince();
  pointersWaits_.push_back({std::move(context), since});
  auto generation = pointersGeneration_;
  // Two devices of one model share their settings, so they are listed once.
  std::vector<const PointerUse *> listed;
  for (const auto &[key, use] : pointerUses_) {
    if (std::none_of(listed.begin(), listed.end(),
                     [&](const PointerUse *other) { return other->identity == use.identity; })) {
      listed.push_back(&use);
    }
  }
  std::erase_if(pointersWaits_, [&](PointersWait &wait) {
    if (wait.since == generation) {
      return false;
    }
    auto results = wait.context.results();
    auto list = results.initPointers(static_cast<unsigned>(listed.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list[index].setIdentity(listed[index]->identity.c_str());
      list[index].setName(listed[index]->name.c_str());
      list[index].setKind(listed[index]->kind);
      list[index].setWheel(listed[index]->wheel);
    }
    results.setGeneration(generation);
    wait.context.reply();
    return true;
  });
}

void Screen::noticeOutputs() {
  using desktop::compositor::logicalCovering;
  using desktop::compositor::logicalFor;
  followGpu();
  std::vector<OutputUse> uses;
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    const auto &output = outputAt(key);
    // The first is opened before it is listed; one never lit is not reported.
    if (output.display == nullptr) {
      continue;
    }
    auto used = workspaces_.shownOn(key) != nullptr && (inUse(key) || key == primaryKey());
    const auto &size = output.scene.output();
    auto offered = used ? desktop::compositor::offeredAt(output.modes, output.mode)
                        : std::optional<desktop::compositor::DisplayMode>();
    auto lights = offered && offered->hdr;
    auto raises = used && takesHeadroom(output);
    auto range = output.hdr ? output.hdr->range
                 : lights   ? hdrFor(factsOf(output)).range
                            : desktop::display::color::HdrRange{0, 0};
    auto camera = output.camera.height != 0;
    uses.push_back({output.identifier,
                    output.connector,
                    output.identity,
                    output.name,
                    output.builtIn,
                    used,
                    used ? logicalArea(key) : Rectangle{},
                    output.scale,
                    used ? size.width : 0,
                    used ? size.height : 0,
                    used ? output.mode.refreshMillihertz : 0,
                    offered ? offered->minimumRefreshMillihertz : 0,
                    used && (output.mode.minimumRefreshMillihertz != 0),
                    output.modes,
                    shownAs(output),
                    output.widthMillimeters,
                    output.heightMillimeters,
                    used ? desktop::compositor::offeredScales(size.width, size.height, camera)
                         : std::vector<uint32_t>{},
                    lights || raises,
                    (output.hdr && !output.relighting) || (raises && panelOf(output).allowed),
                    range,
                    used ? logicalFor(static_cast<uint32_t>(output.camera.x), output.scale) : 0,
                    used ? logicalCovering(output.camera.width, output.scale) : 0});
  }
  if (uses == outputUses_) {
    return;
  }
  outputUses_ = std::move(uses);
  ++outputsGeneration_;
  for (auto &wait : std::exchange(outputsWaits_, {})) {
    outputs(std::move(wait.context));
  }
}

void Screen::answerWorkspaces() {
  arranged();
  auto generation = workspaces_.generation();
  std::erase_if(workspacesWaits_, [this, generation](WorkspacesWait &wait) {
    if (wait.since == generation) {
      return false;
    }
    auto results = wait.context.results();
    const auto &all = workspaces_.all();
    auto list = results.initWorkspaces(static_cast<unsigned>(all.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list[index].setIdentifier(all[index].identifier);
      list[index].setName(all[index].name.c_str());
      list[index].setWindows(index < held_.size() ? held_[index] : 0);
      list[index].setOutput(outputAt(all[index].output).identifier);
      list[index].setDisplayed(workspaces_.shownOn(all[index].output) == &all[index]);
    }
    results.setShown(workspaces_.shown().identifier);
    results.setGeneration(generation);
    wait.context.reply();
    return true;
  });
}

void Screen::countWindows() {
  // A lent workspace nothing is in goes, unless a person is looking at it.
  for (auto position = workspaces_.count(); position-- > 0;) {
    const auto &each = workspaces_.at(position);
    if (each.lent && each.layout.windows().empty() && each.floating.order().empty() &&
        workspaces_.shownOn(each.output) != &each) {
      workspaces_.reclaim(position);
    }
  }

  std::vector<uint32_t> held;
  held.reserve(workspaces_.count());
  for (const auto &workspace : workspaces_.all()) {
    uint32_t count = 0;
    for (auto window : workspace.layout.windows()) {
      count += isDialog(window) ? 0 : 1;
    }
    for (auto window : workspace.floating.order()) {
      count += isDialog(window) ? 0 : 1;
    }
    held.push_back(count);
  }
  if (held != held_) {
    held_ = std::move(held);
    workspaces_.changed();
    answerWorkspaces();
  }
}

void Screen::current(desktop::rpc::Compositor::CurrentContext context) {
  auto since = context.params().getSince();
  currentWaits_.push_back({std::move(context), since});
  answerCurrent();
}

void Screen::noticeCurrent() {
  noticeCurrentWindow();
  // After the current window, which the list shows.
  noticeWindows();
  noticeStatuses();
  noticeAsleep();
}

Screen::Entry Screen::asleepEntry(uint32_t identifier, const desktop::compositor::Sleeper &sleeper,
                                  Scene &scene) {
  Entry entry{
      std::make_unique<WindowService>(
          executor_, scene, *this, [this] { wake(); }, identifier, sleeper.title,
          WindowService::Reposition{},
          [this, identifier](std::string_view name) { return chooseCursor(identifier, name); },
          WindowService::Dialog{}, WindowService::Resize{}, WindowService::Capture{},
          WindowService::Popup{}, nullptr, [this] { redecorate(); }),
      nullptr};
  entry.application = sleeper.application;
  entry.restore.id = sleeper.id.empty() ? "window-" + std::to_string(identifier) : sleeper.id;
  entry.asleep = Entry::Asleep{};
  entry.asleep->recorded = !sleeper.id.empty();
  entry.asleep->waits = sleeper.waits || sleeper.id.empty();
  entry.icon = iconFor(sleeper.application);
  return entry;
}

uint32_t Screen::settle(const desktop::compositor::Sleeper &sleeper) {
  auto identifier = nextWindow_++;
  auto entry = asleepEntry(identifier, sleeper, out().scene);
  entry.output = workspaces_.current();
  windows_.push_back(std::move(entry));
  return identifier;
}

std::optional<desktop::compositor::Sleeper> Screen::sleeperOf(uint32_t window) {
  const auto *entry = entryFor(window);
  if (!entry || entry->gone() || entry->parent || entry->drawerSession) {
    return std::nullopt;
  }
  if (entry->asleep) {
    // A crash is forgotten as the computer restarts, so it keeps no window waiting past that.
    return desktop::compositor::Sleeper{entry->application, entry->service->title(),
                                        entry->asleep->recorded ? entry->restore.id : std::string(),
                                        entry->asleep->waits &&
                                            (entry->asleep->why != ::SleepReason::CRASHED)};
  }
  // One with no record comes back only as a program to start afresh, so it has to be an application
  // a person knows, and one that asked to float is a part of its program's others.
  auto recorded = !entry->restore.id.empty();
  auto program = desktop::applications::programOf(entry->application);
  if (!entry->kept || entry->passing ||
      (!recorded &&
       (workspaces_.applicationOf(window).empty() || desktop::applications::isLinux(program) ||
        !catalog_.forProgram(entry->application)))) {
    return std::nullopt;
  }
  return desktop::compositor::Sleeper{entry->application, entry->service->title(),
                                      entry->restore.id, !recorded};
}

uint32_t Screen::asleepAs(const std::string &program, std::string_view restore) {
  for (const auto &entry : windows_) {
    if (entry.asleep && !entry.asleep->closed && (entry.restore.id == restore) &&
        (desktop::applications::programOf(entry.application) == program)) {
      return entry.service->identifier();
    }
  }
  return 0;
}

std::vector<std::string> Screen::asleepWith(uint32_t window) {
  std::vector<std::string> ids;
  const auto *entry = entryFor(window);
  if (!entry) {
    return ids;
  }
  auto program = desktop::applications::programOf(entry->application);
  for (const auto &each : windows_) {
    if (each.asleep && !each.asleep->closed && each.asleep->recorded &&
        (desktop::applications::programOf(each.application) == program)) {
      ids.push_back(each.restore.id);
    }
  }
  return ids;
}

desktop::SystemCallError Screen::setRestore(uint32_t window, desktop::window::Restore restore,
                                            bool &kept) {
  auto *entry = entryFor(window);
  kept = entry && entry->kept && !restore.id.empty();
  if (entry && (entry->passing != restore.id.empty())) {
    entry->passing = restore.id.empty();
    arranged();
  }
  if (!entry || !entry->kept || (entry->restore == restore)) {
    return desktop::SystemCallError::kSuccess;
  }
  auto program = desktop::applications::programOf(entry->application);
  if (restore.id != entry->restore.id) {
    for (const auto &other : windows_) {
      if (!restore.id.empty() && !other.asleep && (&other != entry) &&
          (other.restore.id == restore.id) &&
          (desktop::applications::programOf(other.application) == program)) {
        return desktop::SystemCallError::kExists;
      }
    }
    forgetRestore(*entry);
    // The program came back to it in this window, so the one asleep is no longer anything. It goes
    // without its record, which this window's replaces.
    if (auto *asleep = entryFor(restore.id.empty() ? 0 : asleepAs(program, restore.id))) {
      asleep->restore.id.clear();
      asleep->asleep->closed = true;
      wake();
    }
  }
  if (!restore.id.empty()) {
    records_.keep(program, restore);
  }
  auto named = restore.id != entry->restore.id;
  entry->restore = std::move(restore);
  if (named) {
    arranged();
  }
  return desktop::SystemCallError::kSuccess;
}

void Screen::forgetRestore(Entry &entry) {
  if (!entry.restore.id.empty() && (!entry.asleep || entry.asleep->recorded)) {
    records_.forget(desktop::applications::programOf(entry.application), entry.restore.id);
  }
}

void Screen::wakeAsleep(Entry &asleep, Entry woken) {
  if (asleep.asleep->recorded) {
    woken.restore.id = asleep.restore.id;
  }
  // Where it is stays as it was, so the size its program asks for as it opens is kept for later.
  woken.returned = true;
  woken.wokenAt = monotonicNow();
  woken.icon = iconFor(woken.application);

  // What was drawn meanwhile stays on screen until the program draws.
  replace(asleep, std::move(woken));
  if (file_) {
    file_->resume();
  }
  arrange();
  noteFocus();
  wake();
}

void Screen::replace(Entry &entry, Entry next) {
  next.output = entry.output;
  next.placedOn = entry.placedOn;
  next.attention = entry.attention;
  next.content = entry.content;
  next.ownContent = entry.ownContent;
  next.ownFrame = entry.ownFrame;
  next.surface = entry.surface;
  next.menuAnchor = entry.menuAnchor;
  auto old = std::exchange(entry, std::move(next));
  if (old.server) {
    old.service->retire();
    retired_.push_back(std::move(old));
  }
  if (seat_.focus() == entry.service->identifier()) {
    desktop::compositor::Event event;
    event.kind = desktop::compositor::Input::kFocused;
    entry.service->post(event);
  }
}

void Screen::programCrashed(uint64_t session, uint64_t crash) {
  // Zero is every program the Loader started by itself.
  if (!session) {
    return;
  }
  std::vector<uint32_t> drawn;
  for (const auto &entry : windows_) {
    if (!entry.asleep && !entry.gone() && (drawerSessionOf(entry) == session)) {
      drawn.push_back(entry.service->identifier());
    }
  }
  for (auto window : drawn) {
    if (auto sleeper = sleeperOf(window)) {
      fallAsleep(window, *sleeper, crash);
    } else if (auto *entry = entryFor(window)) {
      entry->server->close();
    }
  }
  if (!drawn.empty()) {
    arrange();
    noteFocus();
    wake();
  }
}

void Screen::fallAsleep(uint32_t window, const desktop::compositor::Sleeper &sleeper,
                        uint64_t crash) {
  if (seat_.relativeOwner() == window || seat_.keyboardOwner() == window) {
    command(desktop::compositor::Command::kReleaseCapture);
  }
  if (dropTarget_ == window) {
    dropTarget_ = 0;
    dropItems_ = nullptr;
  }
  cancelDrag(window);
  attended(window, false);
  statuses_.forget(window);

  auto *entry = entryFor(window);
  auto &scene = outputAt(entry->placedOn).scene;
  auto asleep = asleepEntry(window, sleeper, scene);
  asleep.asleep->why = ::SleepReason::CRASHED;
  asleep.asleep->crash = crash;
  // A person saw it go, or its program may crash each time it starts.
  auto settling = static_cast<uint64_t>(std::chrono::microseconds(kSettling).count());
  if (visible(window) || (entry->wokenAt && (monotonicNow() - entry->wokenAt < settling))) {
    asleep.asleep->waits = true;
  }

  // What it says needs its frame around it.
  if (auto *workspace = workspaces_.holding(window);
      workspace && (workspace->fullScreen() == window)) {
    workspace->fullScreen(0);
    outputAt(workspace->output).scene.settleEffects();
  }
  for (const auto &embedded : entry->embedded) {
    scene.unembed(embedded.service->identifier());
    embedded.server->close();
  }
  for (const auto &connection : entry->connections) {
    connection->close();
  }
  entry->server->close();
  replace(*entry, std::move(asleep));
}

desktop::ChannelHandle Screen::drawAsleep(uint32_t window, desktop::SystemCallError &error) {
  auto *entry = entryFor(window);
  if (!entry || !entry->asleep || entry->gone()) {
    error = desktop::SystemCallError::kNotFound;
    return {};
  }
  if (entry->server) {
    error = desktop::SystemCallError::kBusy;
    return {};
  }
  try {
    auto pair = desktop::base::ChannelRef::create();
    entry->server = std::make_unique<desktop::rpc::Window::Server>(executor_, std::move(pair.first),
                                                                   *entry->service);
    entry->server->onEnded([](void *screen) { static_cast<Screen *>(screen)->wake(); }, this);
    entry->server->start();
    return pair.second.release();
  } catch (const std::exception &) {
    error = desktop::SystemCallError::kNoMemory;
    return {};
  }
}

bool Screen::closeAsleep(uint32_t window) {
  auto *entry = entryFor(window);
  if (!entry || !entry->asleep) {
    return false;
  }
  entry->asleep->closed = true;
  wake();
  return true;
}

void Screen::blank(Entry &entry) {
  if (entry.service->drawn() || (entry.asleep->blankOn == entry.placedOn)) {
    return;
  }
  // One pixel, which the scene stretches over the content, and the face around it once the window
  // changes size.
  SkBitmap pixel;
  pixel.allocPixels(SkImageInfo::MakeN32Premul(1, 1));
  pixel.eraseColor(desktop::drawing::opaque(appearance_.colors.face));
  outputAt(entry.placedOn)
      .scene.show(entry.service->identifier(),
                  desktop::compositor::Buffer(pixel.asImage(), desktop::window::kUnitScale));
  entry.asleep->blankOn = entry.placedOn;
}

desktop::base::Task Screen::endSettling() {
  auto timer = desktop::base::Timer::create();
  timer.setAfter(kSettling);
  (void)co_await desktop::base::Awaitable(executor_, timer.handle());
  settling_ = false;
  arranged();
}

void Screen::noticeAsleep() {
  size_t hash = 0;
  for (const auto &entry : windows_) {
    if (!entry.asleep || entry.asleep->closed) {
      continue;
    }
    auto mix = [&hash](size_t value) { hash = hash * 1000003 ^ value; };
    auto window = entry.service->identifier();
    mix(window);
    mix(std::hash<std::string>()(entry.service->title()));
    mix(entry.asleep->crash);
    mix(static_cast<size_t>(entry.asleep->why) * 4 + (entry.asleep->waits ? 2 : 0) +
        (!locked_ && visible(window) ? 1 : 0));
  }
  if (hash == asleepHash_) {
    return;
  }
  asleepHash_ = hash;
  ++asleepGeneration_;
  answerAsleep();
}

void Screen::answerAsleep() {
  std::erase_if(asleepWaits_, [this](AsleepWait &wait) {
    if (wait.since == asleepGeneration_) {
      return false;
    }
    std::vector<const Entry *> listed;
    for (const auto &entry : windows_) {
      if (entry.asleep && !entry.asleep->closed) {
        listed.push_back(&entry);
      }
    }
    auto results = wait.context.results();
    auto list = results.initWindows(static_cast<unsigned>(listed.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      const auto &entry = *listed[index];
      auto window = entry.service->identifier();
      list[index].setWindow(window);
      list[index].setApplication(entry.application);
      list[index].setTitle(entry.service->title());
      list[index].setId(entry.restore.id);
      list[index].setRecorded(entry.asleep->recorded);
      list[index].setWhy(entry.asleep->why);
      list[index].setWaits(entry.asleep->waits);
      list[index].setCrash(entry.asleep->crash);
      list[index].setShown(!locked_ && visible(window));
    }
    results.setGeneration(asleepGeneration_);
    wait.context.reply();
    return true;
  });
}

void Screen::asleep(desktop::rpc::Compositor::AsleepContext context) {
  noticeCurrent();
  auto since = context.params().getSince();
  asleepWaits_.push_back({std::move(context), since});
  answerAsleep();
}

uint32_t Screen::lookedAt() {
  const auto *entry = entryFor(seat_.focus());
  if (!entry) {
    return 0;
  }
  return rootOf(entry->popupRoot ? entry->popupRoot : seat_.focus());
}

uint32_t Screen::windowAmong(const std::vector<uint64_t> &programs,
                             const std::string &application) {
  auto looked = lookedAt();
  // Only windows of their own in a workspace, not their dialogs and popups.
  auto among = [&](auto belongs) {
    uint32_t found = 0;
    for (const auto &entry : windows_) {
      auto window = entry.service->identifier();
      if (!entry.asleep && !entry.gone() && belongs(entry) && workspaces_.holding(window) &&
          !isPanel(window) && (rootOf(window) == window) && (found != looked)) {
        found = window;
      }
    }
    return found;
  };
  for (auto program : programs) {
    if (auto found = program ? among([program](const Entry &entry) {
          return drawerSessionOf(entry) == program;
        })
                             : 0) {
      return found;
    }
  }
  return application.empty() ? 0 : among([&](const Entry &entry) {
    return desktop::applications::programOf(entry.application) == application;
  });
}

void Screen::attend(desktop::rpc::Compositor::AttendContext context,
                    const std::vector<uint64_t> &programs, const std::string &application,
                    std::string line) {
  auto window = windowAmong(programs, application);
  if (!window || (window == lookedAt())) {
    context.results().setWindow(window != 0);
    context.reply();
    return;
  }
  attending_.push_back({std::move(context), window, std::move(line)});
  showAsked(window);
}

void Screen::showAsked(uint32_t window) {
  auto generation = statuses_.generation();
  auto last = std::ranges::find(attending_.rbegin(), attending_.rend(), window, &Attending::window);
  if (last != attending_.rend()) {
    statuses_.ask(window, last->line, monotonicNow());
  } else {
    statuses_.answered(window);
  }
  if (statuses_.generation() != generation) {
    redecorate();
    followTip();
    wake();
  }
}

void Screen::attended(uint32_t window, bool there) {
  auto answered = std::erase_if(attending_, [&](Attending &waiting) {
    if (waiting.window != window) {
      return false;
    }
    waiting.context.results().setWindow(there);
    waiting.context.reply();
    return true;
  });
  if (answered) {
    showAsked(window);
  }
}

void Screen::withdraw(const desktop::base::rpc::Server &caller) {
  std::vector<uint32_t> windows;
  std::erase_if(attending_, [&](const Attending &waiting) {
    if (waiting.context.replyTarget().server != &caller) {
      return false;
    }
    windows.push_back(waiting.window);
    return true;
  });
  for (auto window : windows) {
    showAsked(window);
  }
}

void Screen::look() {
  auto window = lookedAt();
  attended(window, true);
  if (!statuses_.look(window)) {
    return;
  }
  if (auto *service = windowFor(window)) {
    desktop::compositor::Event event;
    event.kind = desktop::compositor::Input::kStatusSeen;
    service->post(event);
  }
  redecorate();
  followTip();
}

desktop::window::StatusState Screen::setStatus(uint32_t window, desktop::window::Status status) {
  auto generation = statuses_.generation();
  const auto *entry = entryFor(window);
  auto shown = statuses_.set(window, std::move(status), lookedAt() == window,
                             entry && mayInterrupt(*entry), monotonicNow());
  if (statuses_.generation() != generation) {
    redecorate();
    followTip();
    wake();
  }
  return shown;
}

bool Screen::mayInterrupt(const Entry &entry) const {
  return entry.interrupts && (!interruptAllowed_ || interruptAllowed_(entry.application));
}

void Screen::allowInterrupts(std::function<bool(const std::string &)> allows) {
  interruptAllowed_ = std::move(allows);
  interruptsChanged();
}

void Screen::interruptsChanged() {
  auto generation = statuses_.generation();
  for (const auto &entry : windows_) {
    statuses_.permit(entry.service->identifier(), mayInterrupt(entry));
  }
  if (statuses_.generation() != generation) {
    redecorate();
    wake();
  }
}

void Screen::noticeStatuses() {
  size_t hash = 0;
  if (!statuses_.all().empty()) {
    auto mix = [&hash](size_t value) { hash = hash * 1000003 ^ value; };
    mix(statuses_.generation());
    for (const auto &[window, held] : statuses_.all()) {
      const auto *entry = entryFor(window);
      const auto *workspace = workspaces_.holding(window);
      mix(window);
      mix(std::hash<std::string>()(entry ? entry->service->title() : std::string()));
      mix(workspace ? workspace->identifier : 0);
      mix(visible(window));
    }
  }
  if (hash == statusesHash_) {
    return;
  }
  statusesHash_ = hash;
  ++statusesGeneration_;
  answerStatuses();
}

void Screen::answerStatuses() {
  std::erase_if(statusesWaits_, [this](StatusesWait &wait) {
    if (wait.since == statusesGeneration_) {
      return false;
    }
    auto results = wait.context.results();
    auto list = results.initStatuses(static_cast<unsigned>(statuses_.all().size()));
    unsigned index = 0;
    for (const auto &[window, held] : statuses_.all()) {
      auto built = list[index++];
      built.setWindow(window);
      if (const auto *entry = entryFor(window)) {
        built.setApplication(entry->application);
        built.setTitle(entry->service->title());
      }
      const auto *workspace = workspaces_.holding(window);
      built.setWorkspace(workspace ? workspace->identifier : 0);
      built.setShown(visible(window));
      built.setSerial(held.serial);
      built.setSince(held.since);
      desktop::window::write(held.shown(), built.initStatus());
    }
    results.setGeneration(statusesGeneration_);
    wait.context.reply();
    return true;
  });
}

void Screen::statuses(desktop::rpc::Compositor::StatusesContext context) {
  noticeCurrent();
  auto since = context.params().getSince();
  statusesWaits_.push_back({std::move(context), since});
  answerStatuses();
}

desktop::SystemCallError Screen::showStatus(uint32_t window, uint64_t serial, ::StatusAnswer answer,
                                            std::string_view action) {
  auto *entry = entryFor(window);
  if (!entry || !statuses_.of(window)) {
    return desktop::SystemCallError::kNotFound;
  }
  desktop::compositor::Event event;
  switch (answer) {
  case ::StatusAnswer::SHOW:
    // Told before the window comes forward, which ends a status that was only to be seen. One the
    // desktop asks is not the program's.
    event.kind = desktop::compositor::Input::kStatusChosen;
    if (!statuses_.asking(window)) {
      entry->service->post(event);
    }
    bringForward(window);
    return desktop::SystemCallError::kSuccess;
  case ::StatusAnswer::ACTION:
    if (!statuses_.offers(window, serial, action)) {
      return desktop::SystemCallError::kNotFound;
    }
    event.kind = desktop::compositor::Input::kStatusAction;
    event.command.assign(action);
    activations_.allow(drawerSessionOf(*entry), monotonicNow());
    entry->service->post(event);
    return desktop::SystemCallError::kSuccess;
  case ::StatusAnswer::DISMISS:
    if (!statuses_.dismiss(window, serial)) {
      return desktop::SystemCallError::kNotFound;
    }
    event.kind = desktop::compositor::Input::kStatusAction;
    entry->service->post(event);
    redecorate();
    followTip();
    wake();
    return desktop::SystemCallError::kSuccess;
  }
  return desktop::SystemCallError::kInvalid;
}

void Screen::followTip(bool pressed) {
  auto captioned = seat_.captioned();
  const auto *held = statuses_.of(captioned.window);
  auto window = held && !held->asked.line.empty() ? captioned.window : 0;
  if (window != tipWindow_) {
    tipWindow_ = window;
    tipShown_ = false;
    tipDue_ = window ? monotonicNow() + kTipDelay : 0;
  }
  // Not again until the pointer has left the tab.
  if (pressed) {
    tipShown_ = false;
    tipDue_ = 0;
  }

  auto key = outputUnder(seat_.x(), seat_.y());
  for (uint32_t each = 0; each < outputs_.size(); ++each) {
    auto &output = outputAt(each);
    if (tipShown_ && each == key) {
      auto tab = toOwn(output, captioned.tab);
      output.scene.tip(held->asked.line, tab.x, tab.bottom());
    } else {
      output.scene.tip({}, 0, 0);
    }
    if (output.active && output.scene.dirty()) {
      wake(output);
    }
  }

  if (!tipDue_ || tipWatching_) {
    return;
  }
  if (!tipTimer_.valid()) {
    try {
      tipTimer_ = desktop::base::Timer::create();
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("Could not make the timer for a tab's status (%s).", thrown.what());
      return;
    }
  }
  tipWatching_ = true;
  executor_.spawn(watchTip());
}

desktop::base::Task Screen::watchTip() {
  // Until the line is shown or the pointer has gone. Coming to another tab before then only moves
  // the deadline.
  while (tipDue_) {
    if (monotonicNow() >= tipDue_) {
      tipDue_ = 0;
      tipShown_ = true;
      break;
    }
    tipTimer_.set(desktop::base::Deadline(std::chrono::microseconds(tipDue_)),
                  std::chrono::microseconds(kTipSlack));
    auto status = co_await desktop::base::Awaitable(executor_, tipTimer_.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logWarning("Waiting to show a tab's status failed with %ld.",
                                static_cast<long>(status));
      tipDue_ = 0;
    }
  }
  tipWatching_ = false;
  followTip();
}

void Screen::noticeCurrentWindow() {
  // A window in a workspace taking focus becomes current, as the window it is a dialog of. Focus on
  // the panel, its dialogs or an overlay, such as the current window's own menu, leaves it be while
  // it is shown, and otherwise makes current the window showing the workspace would focus.
  auto focused = seat_.focus();
  auto next = current_;
  if (focused && workspaces_.holding(focused) && !isPanel(rootOf(focused))) {
    next = rootOf(focused);
  } else if (!next || !visible(next)) {
    // Which can be one of the panel's dialogs, which every workspace shows.
    next = rootOf(focusIn(workspaces_.shown()));
    next = isPanel(next) ? 0 : next;
  }
  const auto *entry = next ? entryFor(next) : nullptr;
  if (!entry || entry->gone() || !visible(next)) {
    next = 0;
    entry = nullptr;
  }
  const auto &title = entry ? entry->service->title() : std::string();
  const auto &application = entry ? entry->application : std::string();
  auto output = outputAt(next ? outputOf(next) : workspaces_.current()).identifier;
  if (next == current_ && title == currentTitle_ && application == currentApplication_ &&
      output == currentOutput_) {
    return;
  }
  current_ = next;
  currentTitle_ = title;
  currentApplication_ = application;
  currentOutput_ = output;
  ++currentGeneration_;
  answerCurrent();
}

void Screen::answerCurrent() {
  std::erase_if(currentWaits_, [this](CurrentWait &wait) {
    if (wait.since == currentGeneration_) {
      return false;
    }
    auto results = wait.context.results();
    results.setWindow(current_);
    results.setTitle(currentTitle_.c_str());
    results.setApplication(currentApplication_.c_str());
    results.setOutput(currentOutput_);
    results.setGeneration(currentGeneration_);
    wait.context.reply();
    return true;
  });
}

std::vector<Screen::Listed> Screen::listed() {
  std::vector<Listed> list;
  auto focused = seat_.focus();
  for (const auto &entry : windows_) {
    if (entry.trusted || entry.tooltip || entry.dragIcon || entry.withdrawn || entry.gone()) {
      continue;
    }
    Listed listing;
    listing.identifier = entry.service->identifier();
    listing.entry = &entry;
    if (entry.parent) {
      listing.kind = ::WindowKind::DIALOG;
      listing.owner = entry.parent;
    } else if (entry.menu) {
      listing.kind = ::WindowKind::MENU;
      listing.owner = entry.popupOwner;
    } else if (entry.popupOwner) {
      listing.kind = ::WindowKind::POPUP;
      listing.owner = entry.popupOwner;
    } else if (entry.hud) {
      listing.kind = ::WindowKind::HUD;
      listing.owner = panelOn(entry.output);
    } else if (entry.panelOutput) {
      listing.kind = ::WindowKind::PANEL;
    } else if (std::ranges::any_of(overlays_, [&](const Overlay &overlay) {
                 return overlay.window == listing.identifier;
               })) {
      listing.kind = ::WindowKind::OVERLAY;
    }
    listing.focused = focused == listing.identifier;
    listing.current = current_ == listing.identifier;
    listing.shown = visible(listing.identifier);
    if (const auto *workspace = workspaces_.holding(listing.identifier)) {
      listing.workspace = workspace->identifier;
    }
    list.push_back(listing);
  }
  return list;
}

void Screen::noticeWindows() {
  size_t hash = 0;
  auto mix = [&hash](size_t value) { hash = hash * 1000003 ^ value; };
  for (const auto &listing : listed()) {
    mix(listing.identifier);
    mix(static_cast<size_t>(listing.kind));
    mix(listing.owner);
    mix(std::hash<std::string>()(listing.entry->application));
    mix(std::hash<std::string>()(listing.entry->service->title()));
    mix(listing.entry->service->offersAutomation() | listing.focused << 1 | listing.current << 2 |
        listing.shown << 3);
    mix(listing.workspace);
  }
  if (hash == listedHash_) {
    return;
  }
  listedHash_ = hash;
  ++windowsGeneration_;
  answerWindows();
}

void Screen::answerWindows() {
  if (std::ranges::all_of(windowsWaits_, [this](const WindowsWait &wait) {
        return wait.since == windowsGeneration_;
      })) {
    return;
  }
  auto list = listed();
  std::erase_if(windowsWaits_, [&](WindowsWait &wait) {
    if (wait.since == windowsGeneration_) {
      return false;
    }
    const auto *borrower = borrowerOn(*wait.context.replyTarget().server);
    auto own = borrower ? lentTo(*borrower) : 0;
    auto results = wait.context.results();
    auto windows = results.initWindows(static_cast<unsigned>(list.size()));
    for (unsigned index = 0; index < windows.size(); ++index) {
      const auto &listing = list[index];
      auto built = windows[index];
      built.setIdentifier(listing.identifier);
      built.setKind(listing.kind);
      built.setOwner(listing.owner);
      built.setApplication(listing.entry->application);
      built.setTitle(listing.entry->service->title());
      built.setAutomatable(listing.entry->service->offersAutomation());
      built.setFocused(listing.focused);
      built.setCurrent(listing.current);
      built.setShown(listing.shown);
      built.setWorkspace(listing.workspace);
      built.setAside(own && listing.workspace == own);
    }
    results.setGeneration(windowsGeneration_);
    wait.context.reply();
    return true;
  });
}

bool Screen::highlight(uint32_t window, Rectangle area, const desktop::base::rpc::Server &caller) {
  if (area.empty()) {
    highlight_.reset();
    placeHighlight();
    return true;
  }
  auto list = listed();
  if (std::ranges::find(list, window, &Listed::identifier) == list.end()) {
    return false;
  }
  highlight_ = Highlight{window, area, &caller};
  placeHighlight();
  return true;
}

void Screen::placeHighlight() {
  Rectangle shown;
  uint32_t key = 0;
  if (highlight_) {
    const auto *entry = entryFor(highlight_->window);
    if (!entry || entry->gone()) {
      highlight_.reset();
    } else if (visible(highlight_->window) && !entry->ownContent.empty()) {
      using desktop::compositor::pixelsAt;
      using desktop::compositor::pixelsFor;
      const auto &area = highlight_->area;
      auto scale = outputAt(entry->placedOn).scale;
      Rectangle within{entry->ownContent.x + pixelsAt(area.x, scale),
                       entry->ownContent.y + pixelsAt(area.y, scale), pixelsFor(area.width, scale),
                       pixelsFor(area.height, scale)};
      shown = within.meet(entry->ownContent);
      key = entry->placedOn;
    }
  }
  if (shown.empty()) {
    shown = {};
  }
  // On the window's output, in its pixels, and on no other.
  for (uint32_t each = 0; each < outputs_.size(); ++each) {
    auto &output = outputAt(each);
    auto wanted = each == key && !shown.empty() ? shown : Rectangle{};
    if (wanted != output.scene.highlight()) {
      output.scene.highlight(wanted);
      wake();
    }
  }
}

desktop::SystemCallError Screen::lendWorkspace(std::string_view name, uint64_t session,
                                               const desktop::base::rpc::Server &caller) {
  if (!desktop::compositor::Workspaces::acceptable(name)) {
    return desktop::SystemCallError::kInvalid;
  }
  auto *borrower = borrowerOn(caller);
  if (!borrower) {
    borrowers_.push_back({.caller = &caller, .session = session, .name = {}, .opening = {}});
    borrower = &borrowers_.back();
  }
  borrower->name = name;
  if (auto own = lentTo(*borrower)) {
    renameWorkspace(workspaces_.find(own), name);
  }
  return desktop::SystemCallError::kSuccess;
}

desktop::SystemCallError Screen::useWindow(uint32_t window,
                                           const desktop::base::rpc::Server &caller) {
  auto *borrower = borrowerOn(caller);
  if (!borrower) {
    return desktop::SystemCallError::kNotReady;
  }
  auto list = listed();
  if (window && std::ranges::find(list, window, &Listed::identifier) == list.end()) {
    return desktop::SystemCallError::kNotFound;
  }
  borrower->window = window;
  rankPrograms();
  return desktop::SystemCallError::kSuccess;
}

desktop::SystemCallError Screen::setAside(uint32_t window, bool aside,
                                          const desktop::base::rpc::Server &caller) {
  auto *borrower = borrowerOn(caller);
  if (!borrower) {
    return desktop::SystemCallError::kNotReady;
  }
  auto root = rootOf(window);
  const auto *entry = entryFor(root);
  if (!entry || entry->withdrawn) {
    return desktop::SystemCallError::kNotFound;
  }
  const auto *from = workspaces_.holding(root);
  if (!from || entry->session == borrower->session ||
      launchedBy(borrower->session, entry->session)) {
    return desktop::SystemCallError::kInvalid;
  }

  auto key = from->output;
  uint32_t successor = 0;
  if (aside) {
    if (from->identifier == lentTo(*borrower)) {
      return desktop::SystemCallError::kSuccess;
    }
    if (!workspaces_.setAside(root, workspaceOf(*borrower), successor)) {
      return desktop::SystemCallError::kNoMemory;
    }
  } else {
    if (!from->lent) {
      return desktop::SystemCallError::kSuccess;
    }
    if (!workspaces_.bringBack(root, successor)) {
      return desktop::SystemCallError::kNotReady;
    }
  }
  gatherDialogs();
  settleFocus(key, successor);
  return desktop::SystemCallError::kSuccess;
}

desktop::SystemCallError Screen::showWindow(uint32_t window, uint64_t session) {
  auto root = rootOf(window);
  const auto *entry = entryFor(root);
  if (!entry || entry->withdrawn) {
    return desktop::SystemCallError::kNotFound;
  }
  if (!workspaces_.holding(root)) {
    return desktop::SystemCallError::kInvalid;
  }
  noteFocus();
  if (locked_ || trusted_ ||
      (!activations_.inUse(session, focusedSession_, monotonicNow()) &&
       !launchedBy(session, focusedSession_))) {
    return desktop::SystemCallError::kNotReady;
  }
  bringForward(root);
  return desktop::SystemCallError::kSuccess;
}

desktop::SystemCallError Screen::askToClose(uint32_t window) {
  const auto *entry = entryFor(window);
  if (!entry || entry->withdrawn) {
    return desktop::SystemCallError::kNotFound;
  }
  if (!workspaces_.holding(window)) {
    return desktop::SystemCallError::kInvalid;
  }
  closeWindow(window);
  return desktop::SystemCallError::kSuccess;
}

void Screen::endAutomation(const desktop::base::rpc::Server &caller) {
  if (highlight_ && highlight_->caller == &caller) {
    highlight_.reset();
    placeHighlight();
  }
  auto found = std::ranges::find(borrowers_, &caller, &Borrower::caller);
  if (found == borrowers_.end()) {
    return;
  }
  auto own = lentTo(*found);
  borrowers_.erase(found);
  if (own) {
    deleteWorkspace(workspaces_.find(own));
  }
  rankPrograms();
}

Screen::Borrower *Screen::borrowerOn(const desktop::base::rpc::Server &caller) {
  auto found = std::ranges::find(borrowers_, &caller, &Borrower::caller);
  return found == borrowers_.end() ? nullptr : &*found;
}

Screen::Borrower *Screen::borrowerOf(uint64_t session) {
  if (!session) {
    return nullptr;
  }
  auto found = std::ranges::find_if(borrowers_, [&](const Borrower &borrower) {
    const auto *window = entryFor(borrower.window);
    return borrower.session == session ||
           (window && window->session == session && workspaces_.holding(borrower.window));
  });
  return found == borrowers_.end() ? nullptr : &*found;
}

Screen::Borrower *Screen::borrowerFor(uint64_t session, uint64_t now) {
  for (auto &borrower : borrowers_) {
    std::erase_if(borrower.opening,
                  [now](const Borrower::Opening &opening) { return opening.until <= now; });
    if (std::ranges::contains(borrower.opening, session, &Borrower::Opening::session)) {
      return &borrower;
    }
  }
  auto *borrower = borrowerOf(session);
  return borrower && borrower->session != session ? borrower : nullptr;
}

uint32_t Screen::lentTo(const Borrower &borrower) const {
  auto position = workspaces_.find(borrower.workspace);
  return position < workspaces_.count() && workspaces_.all()[position].lent ? borrower.workspace
                                                                            : 0;
}

size_t Screen::workspaceOf(Borrower &borrower) {
  if (auto own = lentTo(borrower)) {
    return workspaces_.find(own);
  }
  auto position = workspaces_.lend(borrower.name);
  borrower.workspace = position < workspaces_.count() ? workspaces_.at(position).identifier : 0;
  return position;
}

bool Screen::used(uint32_t window) {
  return std::ranges::any_of(borrowers_, [&](const Borrower &borrower) {
    return borrower.window && (borrower.window == window || rootOf(borrower.window) == window);
  });
}

bool Screen::launchedBy(uint64_t session, uint64_t by) const {
  auto found = std::ranges::find_if(lineages_,
                                    [&](const auto &lineage) { return lineage.first == session; });
  return by && found != lineages_.end() && std::ranges::contains(found->second, by);
}

void Screen::gatherDialogs() {
  for (const auto &entry : windows_) {
    auto identifier = entry.service->identifier();
    auto root = rootOf(identifier);
    const auto *there = root == identifier ? nullptr : workspaces_.holding(root);
    if (there && workspaces_.holding(identifier)) {
      uint32_t ignored = 0;
      workspaces_.send(identifier, workspaces_.find(there->identifier), ignored);
    }
  }
}

void Screen::settleFocus(uint32_t key, uint32_t successor) {
  auto focused = seat_.focus();
  if (auto *home = workspaces_.holding(focused); home && home->layout.holds(focused)) {
    home->layout.select(focused);
  }
  if (focused && visible(focused)) {
    successor = focused;
  } else if (!successor || !visible(successor)) {
    successor = focusIn(*workspaces_.shownOn(key));
  }
  arrange(successor, Motion::kEase);
  if (successor) {
    focus(successor);
  }
  wake();
}

void Screen::listWindows(desktop::rpc::Compositor::WindowsContext context) {
  noticeWindows();
  auto since = context.params().getSince();
  windowsWaits_.push_back({std::move(context), since});
  answerWindows();
}

desktop::ChannelHandle Screen::automate(uint32_t window, desktop::SystemCallError &error) {
  reap();
  auto list = listed();
  auto found = std::ranges::find(list, window, &Listed::identifier);
  if (found == list.end()) {
    error = desktop::SystemCallError::kNotFound;
    return {};
  }
  auto &service = *found->entry->service;
  if (!service.offersAutomation()) {
    error = desktop::SystemCallError::kNoCall;
    return {};
  }
  desktop::base::ChannelPair pair;
  try {
    pair = desktop::base::ChannelRef::create();
  } catch (const std::exception &thrown) {
    desktop::base::logWarning("Could not make a channel to a window's controls: %s.",
                              thrown.what());
    error = desktop::SystemCallError::kNoMemory;
    return {};
  }
  error = service.automate(std::move(pair.first));
  if (error != desktop::SystemCallError::kSuccess) {
    return {};
  }
  return pair.second.release();
}

void Screen::followGuide() {
  if (!shortcuts_.alone()) {
    guideDue_ = 0;
    if (std::exchange(guideShown_, false)) {
      tellPanel(desktop::compositor::Input::kGuideEnd);
    }
    return;
  }
  if (guideShown_ || guideDue_ || !anyPanel()) {
    return;
  }
  guideDue_ = monotonicNow() + kGuideDelay;
  if (!guideTimer_.valid()) {
    try {
      guideTimer_ = desktop::base::Timer::create();
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("Could not make the timer for the guide to the keys (%s).",
                                thrown.what());
      return;
    }
  }
  if (!guideWatching_) {
    guideWatching_ = true;
    executor_.spawn(watchGuide());
  }
}

desktop::base::Task Screen::watchGuide() {
  // Until Super is let go or used, or the guide is shown. Holding Super again before the wait ends
  // only moves the deadline.
  while (guideDue_) {
    if (monotonicNow() >= guideDue_) {
      guideDue_ = 0;
      guideShown_ = true;
      tellPanel(desktop::compositor::Input::kGuide);
      break;
    }
    guideTimer_.set(desktop::base::Deadline(std::chrono::microseconds(guideDue_)),
                    std::chrono::microseconds(kGuideSlack));
    auto status = co_await desktop::base::Awaitable(executor_, guideTimer_.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logWarning("Waiting to show the guide to the keys failed with %ld.",
                                static_cast<long>(status));
      guideDue_ = 0;
      break;
    }
  }
  guideWatching_ = false;
}

void Screen::screenshot(desktop::rpc::Compositor::ScreenshotContext context, Payer payer) {
  Aim aim{.subject = context.params().getSubject(), .output = workspaces_.current()};
  switch (aim.subject) {
  case ::ScreenshotSubject::SELECTION:
    startSelecting(std::move(context), std::move(payer));
    return;
  case ::ScreenshotSubject::WINDOW:
    aim.window = pictured();
    break;
  case ::ScreenshotSubject::SCREEN:
    break;
  default:
    context.fail(desktop::SystemCallError::kInvalid);
    return;
  }
  executor_.spawn(takePicture(std::move(context), std::move(payer), std::move(aim)));
}

desktop::SystemCallError Screen::take(Aim &aim) {
  if (aim.window) {
    aim.output = outputOf(aim.window);
  }
  auto &output = outputAt(aim.output);
  if (auto why = unpicturable(output); why != desktop::SystemCallError::kSuccess) {
    return why;
  }

  const auto &size = output.scene.output();
  if (aim.subject == ::ScreenshotSubject::WINDOW) {
    aim.still = {aim.window ? picturedWith(aim.window) : std::vector<uint32_t>(), true};
    aim.area = output.scene.extentOf(aim.still.windows);
  } else {
    aim.still = {unpictured(), false};
    if (aim.subject == ::ScreenshotSubject::SCREEN) {
      aim.area = {0, 0, size.width, size.height};
    } else if (size.width != aim.size.width || size.height != aim.size.height) {
      return desktop::SystemCallError::kInterrupted;
    }
  }
  return aim.area.empty() ? desktop::SystemCallError::kNotFound
                          : desktop::SystemCallError::kSuccess;
}

desktop::SystemCallError Screen::unpicturable(const Output &output) const {
  // A picture of what the system asks on the trusted path would let it be imitated, and may show
  // what is typed there.
  if (locked_ || trusted_ || idle_.blank() || output.dark || !inUse(keyOf(output))) {
    return desktop::SystemCallError::kNotReady;
  }
  return desktop::SystemCallError::kSuccess;
}

uint32_t Screen::pictured() {
  auto window = seat_.active();
  if (!window || !workspaces_.holding(window)) {
    noticeCurrent();
    window = current_;
  }
  return window;
}

std::vector<uint32_t> Screen::picturedWith(uint32_t window) {
  std::vector<uint32_t> found;
  auto on = outputOf(window);
  for (const auto &entry : windows_) {
    auto identifier = entry.service->identifier();
    if (entry.placedOn == on && !entry.dragIcon && !entry.gone() && visible(identifier) &&
        belongsTo(identifier, window)) {
      found.push_back(identifier);
    }
  }
  return found;
}

std::vector<uint32_t> Screen::unpictured() const {
  std::vector<uint32_t> found;
  for (const auto &entry : windows_) {
    auto unasked =
        entry.hud && (entry.tooltip || entry.hudRequest.toast() ||
                      entry.hudRequest.place == desktop::compositor::HudPlace::kNotification);
    if (unasked || entry.dragIcon) {
      found.push_back(entry.service->identifier());
    }
  }
  return found;
}

namespace {
// The memory of a screenshot, mapped, and whether the GPU has been heard from about it and filled
// it. Shared with what reads it back from the GPU, which may finish after nobody waits for it.
struct Picture {
  uint32_t width = 0;
  uint32_t height = 0;
  desktop::base::Pageset pages;
  desktop::base::Vmar mapping;
  void *pixels = nullptr;
  bool read = false;
  bool drawn = false;

  size_t stride() const { return size_t{width} * sizeof(uint32_t); }

  // Null if there is no memory for it. Clearing the pages takes as long as a frame may on a large
  // screen, so it is for a worker.
  static std::shared_ptr<Picture> make(uint32_t width, uint32_t height) {
    auto made = std::make_shared<Picture>();
    made->width = width;
    made->height = height;
    auto bytes = made->stride() * height;
    try {
      made->pages = desktop::base::Pageset::create(bytes);
      made->pages.alloc(0, bytes);
      made->mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, bytes);
      made->pixels = reinterpret_cast<void *>(
          made->mapping.map(made->pages, bytes, desktop::MemoryPermissions::kReadWrite,
                            desktop::MemoryCache::kWriteBack, 0, made->mapping.start()));
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("A screenshot of %zu bytes could not be held: %s.", bytes,
                                thrown.what());
      return nullptr;
    }
    return made;
  }
};

// How often a screenshot asks whether the GPU has finished with it, and how long it goes on asking.
constexpr std::chrono::milliseconds kPictureAsks(1);
constexpr std::chrono::seconds kPictureWait(5);
} // namespace

desktop::base::Task Screen::takePicture(desktop::rpc::Compositor::ScreenshotContext context,
                                        Payer payer, Aim aim) {
  // A window may have moved, or the session locked, while the memory was made.
  std::shared_ptr<Picture> picture;
  for (;;) {
    if (auto why = take(aim); why != desktop::SystemCallError::kSuccess) {
      context.fail(why);
      co_return;
    }
    if (picture && picture->width == aim.area.width && picture->height == aim.area.height) {
      break;
    }
    picture = co_await pictures_.run([width = aim.area.width, height = aim.area.height] {
      return Picture::make(width, height);
    });
    if (!picture) {
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }
  }
  if (payer && payer->valid()) {
    picture->pages.chargeIfRunning(payer->handle());
  }

  auto &output = outputAt(aim.output);
  auto composition = compositionOf(output);
  auto info =
      SkImageInfo::Make(static_cast<int>(aim.area.width), static_cast<int>(aim.area.height),
                        kBGRA_8888_SkColorType, kPremul_SkAlphaType,
                        composition.preferred ? composition.preferred : SkColorSpace::MakeSRGB());
  SkPixmap into(info, picture->pixels, picture->stride());
  if (onGpu(output)) {
    // A mirror a queued present may still sample is as its last pass drew it.
    if (output.presentsQueued.empty()) {
      refreshMirrors(output);
    }
    auto started = output.gpu->readStill(output.scene, aim.area, aim.still, info,
                                         [picture, into](const SkPixmap *pixels) {
                                           picture->read = true;
                                           picture->drawn = pixels && pixels->readPixels(into);
                                         });
    gpuWorked();
    if (started) {
      // The output may leave the GPU, or be gone, before the GPU has finished.
      auto device = output.gpu->sharedDevice();
      auto until = desktop::base::deadlineAfter(kPictureWait);
      auto timer = desktop::base::Timer::create();
      while (!picture->read && desktop::base::MonotonicClock::now() < until) {
        timer.setAfter(kPictureAsks, std::chrono::nanoseconds(0));
        co_await desktop::base::Awaitable(executor_, timer.handle());
        device->context().checkFinished();
      }
    }
  } else if (auto surface = SkSurfaces::WrapPixels(into)) {
    // New pages are zero, which is clear.
    auto *canvas = surface->getCanvas();
    canvas->translate(-static_cast<float>(aim.area.x), -static_cast<float>(aim.area.y));
    output.scene.paintStill(*canvas, aim.area, aim.still);
    picture->drawn = true;
  }
  if (!picture->drawn) {
    desktop::base::logWarning("A screenshot could not be drawn.");
    context.fail(desktop::SystemCallError::kUnexpected);
    co_return;
  }

  auto results = context.results();
  results.setWidth(picture->width);
  results.setHeight(picture->height);
  results.setStride(static_cast<uint32_t>(picture->stride()));
  WindowService::describe(composition, results.initColor());
  context.handles.pages = std::move(picture->pages);
  context.reply();
}

void Screen::startSelecting(desktop::rpc::Compositor::ScreenshotContext context, Payer payer) {
  if (selecting_) {
    context.fail(desktop::SystemCallError::kBusy);
    return;
  }
  if (auto why = unpicturable(outputAt(workspaces_.current()));
      why != desktop::SystemCallError::kSuccess) {
    context.fail(why);
    return;
  }

  // A window that captured the pointer gives it up, as Super+Escape has it do, so there is a cursor
  // to select with.
  std::vector<Delivery> deliveries;
  seat_.releasePointer(deliveries);
  auto withheld = seat_.withholdPointer(deliveries);
  deliver(deliveries);
  if (!withheld) {
    recursor();
    context.fail(desktop::SystemCallError::kNotReady);
    return;
  }
  selecting_.emplace(Selecting{std::move(context), std::move(payer), {}});
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    if (inUse(key)) {
      outputAt(key).scene.select({});
    }
  }
  recursor();
  if (seat_.placed()) {
    placeCursor();
    cursorChanged(false);
  }
  wake();
}

void Screen::followSelecting(uint16_t button, uint8_t action) {
  // Nobody is left to take the picture, or another button says not to.
  const auto *caller = selecting_->context.replyTarget().server;
  auto pressed = button && action == static_cast<uint8_t>(::ButtonAction::PRESS);
  auto left = button == static_cast<uint16_t>(::Button::LEFT);
  if (!caller || caller->finished() || (pressed && !left)) {
    cancelSelecting();
    return;
  }

  // The pointer's place in an output's own pixels.
  auto &selection = selecting_->selection;
  auto at = [this](const Output &output) {
    return std::pair(toOwn(output, seat_.x() - static_cast<int32_t>(output.x)),
                     toOwn(output, seat_.y() - static_cast<int32_t>(output.y)));
  };
  if (pressed) {
    auto key = outputUnder(seat_.x(), seat_.y());
    const auto &size = outputAt(key).scene.output();
    auto [x, y] = at(outputAt(key));
    selection.press(key, size.width, size.height, x, y);
    return;
  }
  if (!selection.pressed()) {
    return;
  }
  auto key = selection.output();
  auto &output = outputAt(key);
  auto [x, y] = at(output);
  if (selection.move(x, y)) {
    output.scene.select(selection.area());
    wake(output);
  }
  if (!button || !left) {
    return;
  }

  // Let go, where it was pressed for a person who thought better of it.
  auto area = selection.area();
  if (area.empty()) {
    cancelSelecting();
    return;
  }
  auto finished = stopSelecting();
  Aim aim{.subject = ::ScreenshotSubject::SELECTION,
          .output = key,
          .size = output.scene.output(),
          .area = area};
  executor_.spawn(
      takePicture(std::move(finished->context), std::move(finished->payer), std::move(aim)));
}

std::optional<Screen::Selecting> Screen::stopSelecting() {
  auto stopped = std::exchange(selecting_, std::nullopt);
  if (!stopped) {
    return stopped;
  }
  for (auto &output : outputs_) {
    output->scene.stopSelecting();
  }
  std::vector<Delivery> deliveries;
  seat_.returnPointer(deliveries);
  deliver(deliveries);
  recursor();
  wake();
  return stopped;
}

void Screen::cancelSelecting() {
  if (auto stopped = stopSelecting()) {
    stopped->context.fail(desktop::SystemCallError::kInterrupted);
  }
}

void Screen::desktopKeys(::Compositor::DesktopKeysResults::Builder results) const {
  using desktop::compositor::Modifier;
  std::vector<std::pair<std::string, const char *>> keys;
  for (const auto &described : kDesktopKeys) {
    const auto &bindings = shortcuts_.bindings();
    auto found = std::ranges::find(bindings, described.command,
                                   &desktop::compositor::Shortcuts::Binding::command);
    if (found == bindings.end()) {
      continue;
    }
    std::string written;
    if (found->super) {
      written += "Super+";
    }
    if (found->modifiers & Modifier::kControl) {
      written += "Ctrl+";
    }
    if (found->modifiers & Modifier::kAlt) {
      written += "Alt+";
    }
    if (found->modifiers & Modifier::kShift) {
      written += "Shift+";
    }
    written += described.keys ? described.keys : keyName(found->code);
    keys.emplace_back(std::move(written), described.title);
  }
  auto list = results.initKeys(static_cast<unsigned>(keys.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    list[index].setKeys(keys[index].first);
    list[index].setTitle(keys[index].second);
  }
}

void Screen::currentCommands(::Compositor::CurrentCommandsResults::Builder results) {
  noticeCurrent();
  const auto *entry = entryFor(current_);
  const auto *window = windowFor(current_);
  results.setWindow(current_);
  results.setApplication(entry ? entry->application : std::string());
  if (!window) {
    results.initCommands(0);
    return;
  }
  const auto &commands = window->commands();
  auto list = results.initCommands(static_cast<unsigned>(commands.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    const auto &command = commands[index];
    auto built = list[index];
    built.setId(command.id);
    built.setTitle(command.title);
    auto keywords = built.initKeywords(static_cast<unsigned>(command.keywords.size()));
    for (unsigned each = 0; each < keywords.size(); ++each) {
      keywords.set(each, command.keywords[each]);
    }
    built.setKeys(command.keys);
    built.setEnabled(command.enabled);
    built.setToggle(command.checked.has_value());
    built.setChecked(command.checked.value_or(false));
    built.setDestructive(command.destructive);
    built.setMenu(command.menu);
    built.setSeparated(command.separated);
    built.setRadio(command.radio);
  }
}

desktop::SystemCallError Screen::runCommand(uint32_t window, std::string_view id) {
  noticeCurrent();
  auto *service = window && window == current_ ? windowFor(window) : nullptr;
  if (!service) {
    return desktop::SystemCallError::kNotFound;
  }
  const auto &commands = service->commands();
  auto found = std::ranges::find(commands, id, &desktop::window::Command::id);
  if (found == commands.end()) {
    return desktop::SystemCallError::kNotFound;
  }
  if (!found->enabled) {
    return desktop::SystemCallError::kInvalid;
  }
  desktop::compositor::Event event;
  event.kind = desktop::compositor::Input::kCommand;
  event.command.assign(id);
  service->post(event);
  return desktop::SystemCallError::kSuccess;
}

bool Screen::currentMenu(int32_t left, uint32_t width) {
  noticeCurrent();
  auto *entry = entryFor(current_);
  auto key = current_ ? outputOf(current_) : workspaces_.current();
  if (!panelOn(key) || !entry) {
    return false;
  }
  // The press on the panel that asked closed this window's menu, which is what it meant.
  if (std::exchange(menuDismissed_, 0) == current_) {
    return true;
  }
  using desktop::compositor::pixelsFor;
  const auto &output = outputAt(key);
  auto height = panelHeightOn(output);
  entry->barAnchor = toShared(
      output,
      {static_cast<int32_t>(pixelsFor(static_cast<uint32_t>(std::max(left, 0)), output.scale)), 0,
       std::max(pixelsFor(width, output.scale), 1u), pixelsFor(height, output.scale)});
  focus(current_);
  if (auto *window = windowFor(current_)) {
    desktop::compositor::Event event;
    event.kind = desktop::compositor::Input::kMenu;
    window->post(event);
  }
  return true;
}

void Screen::restoreWorkspaces(const desktop::settings::Value *saved) {
  // Nothing starts by itself when the computer went down within kSettling of windows coming back.
  const auto *settling = saved && saved->isObject() ? saved->find("settling") : nullptr;
  auto again = settling && settling->isBoolean() && settling->asBoolean();
  auto wanted = !restoring_ || restoring_();
  std::string why;
  auto restored =
      saved && workspaces_.restore(*saved, why, [&](const desktop::compositor::Sleeper &sleeper) {
        auto waiting = sleeper;
        waiting.waits = waiting.waits || again;
        return wanted ? settle(waiting) : 0;
      });

  // What brings back a window that is not here is no longer wanted.
  std::vector<desktop::compositor::RestoreRecords::Name> held;
  auto asleep = 0u;
  for (const auto &entry : windows_) {
    if (!entry.restore.id.empty() && (!entry.asleep || entry.asleep->recorded)) {
      held.emplace_back(desktop::applications::programOf(entry.application), entry.restore.id);
    }
    asleep += entry.asleep ? 1 : 0;
  }
  records_.retain(std::move(held));
  if (!restored) {
    if (saved) {
      desktop::base::logWarning("The saved workspaces were not used, since %s.", why.c_str());
    }
    return;
  }
  if (asleep) {
    desktop::base::logInfo("Restored %u window(s)%s.", asleep,
                           again ? ", which wait, as the computer restarted soon after the last "
                                   "were"
                                 : "");
    settling_ = true;
    executor_.spawn(endSettling());
  }
  // The displays connected may have a saved place, read after they were arranged without one.
  arrangeOutputs();

  for (auto &output : outputs_) {
    output->scene.settleWorkspace();
  }
  hint(0, {}, 0);
  auto next = visible(seat_.focus()) ? seat_.focus() : focusIn(workspaces_.shown());
  arrange(next);
  if (next) {
    focus(next);
  }
  answerWorkspaces();
  wake();
}

uint32_t Screen::dialogOf(uint32_t window) {
  // Every other window is modal to the lock screen while the session is locked, and to the trusted
  // window while it is open. What interrupts a person over the lock screen can be answered there.
  if (locked_ && lockWindow_ && window != lockWindow_) {
    return showsLocked(window) ? 0 : lockWindow_;
  }
  if (trusted_ && window != trusted_) {
    return trusted_;
  }
  uint32_t found = 0;
  for (auto over = window; over;) {
    uint32_t next = 0;
    for (const auto &entry : windows_) {
      if (entry.parent == over && !entry.modeless && !entry.gone()) {
        next = entry.service->identifier();
      }
    }
    if (next) {
      found = next;
    }
    over = next;
  }
  return found;
}

bool Screen::belongsTo(uint32_t window, uint32_t owner) {
  for (size_t steps = 0; window && steps < windows_.size(); ++steps) {
    if (window == owner) {
      return true;
    }
    const auto *entry = entryFor(window);
    if (!entry) {
      break;
    }
    window = entry->popupOwner ? entry->popupOwner : entry->parent;
  }
  return false;
}

bool Screen::ownsPopup(uint32_t owner, uint32_t window) {
  for (size_t steps = 0; window && steps < windows_.size(); ++steps) {
    const auto *entry = entryFor(window);
    if (!entry || !entry->popupOwner) {
      break;
    }
    if (entry->popupOwner == owner) {
      return true;
    }
    window = entry->popupOwner;
  }
  return false;
}

void Screen::dismiss(uint32_t popup) {
  auto focused = seat_.focus();
  const auto *holder = entryFor(focused);
  auto onPopup = holder && holder->popupOwner;
  auto dismissed = false;
  for (size_t steps = 0; popup && steps < windows_.size(); ++steps) {
    auto *entry = entryFor(popup);
    if (!entry || !entry->popupOwner || focused == popup || ownsPopup(popup, focused) ||
        (onPopup && ownsPopup(focused, popup))) {
      break;
    }
    // A hidden popup, which gave focus up as it hid, stays open for its client to show again.
    if (!entry->withdrawn && !entry->hidden) {
      entry->withdrawn = true;
      entry->service->close();
      dismissed = true;
    }
    popup = entry->popupOwner;
  }
  // The next pass's arrangement takes them out of the scene and the seat.
  if (dismissed) {
    wake();
  }
}

uint32_t Screen::successorOf(uint32_t popup) {
  const auto *entry = entryFor(popup);
  if (!entry) {
    return 0;
  }
  auto root = entry->popupRoot;
  for (size_t steps = 0; steps < windows_.size(); ++steps) {
    auto owner = entry->popupOwner;
    entry = owner ? entryFor(owner) : nullptr;
    if (!entry) {
      break;
    }
    if (!entry->gone() && visible(owner)) {
      return owner;
    }
  }
  // Every popup between has gone, as when a whole menu closes at once.
  const auto *window = entryFor(root);
  return window && !window->gone() && visible(root) ? root : 0;
}

void Screen::present(uint32_t window, bool fullscreen) {
  auto *workspace = workspaces_.holding(window);
  if (workspace == nullptr) {
    return;
  }
  workspace->fullScreen(fullscreen ? window : 0);
  // No closing image, workspace slide or drop hint may cover the fullscreen app.
  outputAt(workspace->output).scene.settleEffects();
  hint(0, {}, 0);
  arrange(window);
  // Present the restored shell or fullscreen geometry even if the client draws no new frame.
  wake();
}

bool Screen::requestFullscreen(uint32_t window, bool enabled, bool &fullscreen,
                               desktop::SystemCallError &error) {
  auto *workspace = workspaces_.holding(window);
  fullscreen = workspace && workspace->fullScreen() == window;
  if (fullscreen == enabled) {
    return true;
  }
  if (!enabled) {
    // A hidden workspace keeps its fullscreen window until it is shown again, so it can let it go
    // while hidden too.
    if (workspace != workspaces_.shownOn(workspace->output)) {
      workspace->fullScreen(0);
      arrange();
    } else {
      present(window, false);
    }
    fullscreen = false;
    return true;
  }
  // A modeless dialog never has the keyboard; its parent is the window being used.
  auto focused = seat_.focus();
  const auto *entry = entryFor(window);
  auto typedAt = entry && entry->modeless ? entry->parent : window;
  if (!workspace || workspace != workspaces_.shownOn(workspace->output) || !visible(window) ||
      (focused != typedAt && !ownsPopup(typedAt, focused))) {
    error = desktop::SystemCallError::kNotReady;
    return false;
  }
  present(window, true);
  focus(window);
  fullscreen = true;
  return true;
}

desktop::SystemCallError Screen::activate(uint32_t window, uint64_t session) {
  const auto *entry = entryFor(window);
  if (!entry || entry->withdrawn) {
    return desktop::SystemCallError::kNotFound;
  }
  if (!activations_.take(session, monotonicNow())) {
    // Routine: a browser asks whenever it shows a window, and only one opened again may.
    desktop::base::logDebug("%s asked to bring a window forward, which it was not allowed to.",
                            entry->application.c_str());
    return desktop::SystemCallError::kAccessDenied;
  }
  bringForward(window);
  return desktop::SystemCallError::kSuccess;
}

desktop::SystemCallError Screen::activateToast(uint32_t window) {
  auto *entry = entryFor(window);
  if (!entry || entry->withdrawn) {
    return desktop::SystemCallError::kNotFound;
  }
  if (locked_ || trusted_) {
    return desktop::SystemCallError::kNotReady;
  }
  if (seat_.focus() != window) {
    entry->returnFocus = seat_.focus();
    focus(window);
    wake();
  }
  return desktop::SystemCallError::kSuccess;
}

void Screen::bringForward(uint32_t window) {
  activations_.settled(window);
  if (auto *entry = entryFor(window)) {
    entry->attention = false;
  }
  if (auto *workspace = workspaces_.holding(window)) {
    // Another window's fullscreen there ends, as focusing it would end it, and the window is the
    // tab its stack shows and the one its workspace focuses when shown.
    if (auto fullscreen = workspace->fullScreen(); fullscreen && fullscreen != window) {
      workspace->fullScreen(0);
    }
    if (workspace->layout.holds(window)) {
      workspace->layout.select(window);
    }
    workspace->focus = window;
    auto position = workspaces_.find(workspace->identifier);
    if ((workspace != workspaces_.shownOn(workspace->output)) ||
        (position != workspaces_.position())) {
      showWorkspace(position);
    }
  }
  arrange(window);
  focus(window);
  wake();
}

desktop::SystemCallError Screen::allowActivation(uint64_t session, uint64_t asker, bool behind,
                                                 bool tab) {
  noteFocus();
  auto now = monotonicNow();

  // What a borrower opens, or a program does whose window it shows, a person uses there; and one
  // opened there may pass that on, as a second instance does that hands its opening to the first.
  auto *borrower = borrowerOf(asker);
  borrower = borrower ? borrower : borrowerFor(asker, now);
  if (borrower && (behind || (borrower->session != asker && focusedSession_ != asker))) {
    if (borrower->opening.size() >= kMaximumOpenings) {
      borrower->opening.erase(borrower->opening.begin());
    }
    borrower->opening.push_back({session, now + desktop::compositor::Activations::kLifetime});
    if (auto waiting = activations_.waitingFor(session, now)) {
      (void)setAside(waiting, true, *borrower->caller);
    }
    return desktop::SystemCallError::kSuccess;
  }
  if (behind) {
    return desktop::SystemCallError::kNotReady;
  }

  // One allowed to come forward itself may pass that on.
  if (!activations_.inUse(asker, focusedSession_, now) && !launchedBy(asker, focusedSession_) &&
      !activations_.take(asker, now)) {
    return desktop::SystemCallError::kNotReady;
  }
  if (auto waiting = activations_.waitingFor(session, now)) {
    if (const auto *entry = entryFor(waiting); entry && !entry->withdrawn) {
      bringForward(waiting);
      return desktop::SystemCallError::kSuccess;
    }
  }
  activations_.allow(session, now, (tab && asker == focusedSession_) ? seat_.focus() : 0);
  return desktop::SystemCallError::kSuccess;
}

void Screen::noteLaunchers(uint64_t session, const std::vector<uint64_t> &launchers) {
  if (!session || launchers.empty() || std::ranges::any_of(lineages_, [&](const auto &lineage) {
        return lineage.first == session;
      })) {
    return;
  }
  if (lineages_.size() >= kMaximumLineages) {
    lineages_.erase(lineages_.begin());
  }
  lineages_.emplace_back(session, launchers);
}

uint64_t Screen::focusedSession() {
  const auto *entry = entryFor(seat_.focus());
  return entry ? drawerSessionOf(*entry) : 0;
}

void Screen::noteFocus() {
  auto session = focusedSession();
  if (session != focusedSession_) {
    activations_.left(focusedSession_, monotonicNow());
    focusedSession_ = session;
    tellClipboard();
  }
}

desktop::base::Async<bool>
Screen::writeClipboard(uint32_t window, std::shared_ptr<const desktop::compositor::Clip> clip,
                       desktop::window::ClipboardKeep keep, uint64_t expires) {
  using desktop::compositor::Clip;
  using desktop::window::ClipboardKeep;
  // Who copied it, as the program drawing the window, and what a person is shown of it: no more
  // than a format's first bytes are read, but a file list's whole, to count it. A copy the same as
  // one the history keeps is given to the history as that one.
  const auto *entry = entryFor(window);
  auto program = entry ? drawerOf(*entry) : std::string();
  auto session = entry ? drawerSessionOf(*entry) : 0;
  struct Seen {
    desktop::compositor::ClipboardSummary summary;
    std::shared_ptr<const Clip> clip;
  };
  Seen seen;
  if (keep == ClipboardKeep::kSecret) {
    // Shown as nothing and kept beside nothing. Nor is it waited on, so the session cannot lock
    // between this being allowed and the clipboard holding it.
    seen = {desktop::compositor::summarize({}, true), clip};
  } else if (clip) {
    std::vector<std::shared_ptr<const Clip>> held;
    for (const auto &other : history_.entries()) {
      if (!other.transient() && other.data && other.data->alike(*clip)) {
        held.push_back(other.data);
      }
    }
    auto look = [clip, held] {
      Seen seen{{}, clip};
      (void)clip->view([&](std::string_view bytes) {
        std::vector<std::pair<std::string_view, std::string_view>> formats;
        for (const auto &format : clip->formats()) {
          auto read = format.name == desktop::window::kClipboardFiles ? format.size
                      : format.name.starts_with("image/")             ? uint64_t{64 * 1024}
                                                                      : uint64_t{4096};
          formats.emplace_back(format.name,
                               bytes.substr(format.offset, std::min(format.size, read)));
        }
        seen.summary = desktop::compositor::summarize(formats, false);
      });
      auto same = std::ranges::find_if(held, [&](const auto &other) { return other->same(*clip); });
      if (same != held.end()) {
        seen.clip = *same;
      }
      return seen;
    };
    seen = clip->large() ? co_await clips_.run(std::move(look)) : look();
  }
  auto now = std::chrono::duration_cast<std::chrono::seconds>(
                 std::chrono::system_clock::now().time_since_epoch())
                 .count();
  auto current = history_.write(std::move(seen.clip), keep, std::move(program), session, now,
                                std::move(seen.summary));
  clipboardExpiry_ = (current && expires) ? monotonicNow() + expires : 0;
  expiringEntry_ = clipboardExpiry_ ? current : 0;
  if (clipboardExpiry_ && !clipboardExpiring_) {
    clipboardExpiring_ = true;
    executor_.spawn(expireClipboard());
  } else if (clipboardExpiry_) {
    // The task waiting sets the timer again for the new expiry once it wakes.
    clipboardTimer_.set(desktop::base::Deadline(std::chrono::microseconds(clipboardExpiry_)));
  }
  clipboardChanged();
  co_return true;
}

void Screen::clipboardChanged() {
  ++clipboardGeneration_;
  tellClipboard();
  answerClipboardHistory();
}

void Screen::clipboardHistory(desktop::rpc::Compositor::ClipboardHistoryContext context) {
  auto since = context.params().getSince();
  clipboardHistoryWaits_.push_back({std::move(context), since});
  answerClipboardHistory();
}

void Screen::answerClipboardHistory() {
  auto generation = history_.generation();
  const auto *current = history_.current();
  auto now = std::chrono::duration_cast<std::chrono::seconds>(
                 std::chrono::system_clock::now().time_since_epoch())
                 .count();
  std::erase_if(clipboardHistoryWaits_, [&](ClipboardHistoryWait &wait) {
    if (wait.since == generation) {
      return false;
    }
    auto results = wait.context.results();
    const auto &entries = history_.entries();
    auto list = results.initEntries(static_cast<unsigned>(entries.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      const auto &entry = entries[index];
      auto item = list[index];
      using Kind = desktop::compositor::ClipboardSummary::Kind;
      item.setId(entry.id);
      item.setKind(entry.summary.kind == Kind::kText     ? ::ClipboardEntryKind::TEXT
                   : entry.summary.kind == Kind::kImage  ? ::ClipboardEntryKind::IMAGE
                   : entry.summary.kind == Kind::kFiles  ? ::ClipboardEntryKind::FILES
                   : entry.summary.kind == Kind::kSecret ? ::ClipboardEntryKind::SECRET
                                                         : ::ClipboardEntryKind::OTHER);
      item.setSummary(capnp::Text::Reader(entry.summary.text.data(), entry.summary.text.size()));
      item.setWidth(entry.summary.width);
      item.setHeight(entry.summary.height);
      item.setCount(entry.summary.count);
      item.setBytes(entry.bytes);
      item.setApplication(capnp::Text::Reader(entry.program.data(), entry.program.size()));
      item.setCopied(entry.copied);
      item.setPinned(entry.pinned);
      item.setCurrent(current && current->id == entry.id);
      item.setTransient(entry.transient());
    }
    results.setGeneration(generation);
    results.setNow(now);
    wait.context.reply();
    return true;
  });
}

desktop::base::Async<desktop::SystemCallError> Screen::useClipboardEntry(uint64_t id, bool paste) {
  // Asked for now, as the launcher closes over the window it goes to.
  auto into = current_;
  const auto *entry = history_.find(id);
  if (!entry) {
    co_return desktop::SystemCallError::kNotFound;
  }
  // A copy pinned in an earlier session has its bytes read back as it is first used.
  if (!entry->data) {
    auto turn = co_await pinning_.lock();
    entry = history_.find(id);
    if (!entry) {
      co_return desktop::SystemCallError::kNotFound;
    }
    if (auto found = pinned_.find(id); !entry->data) {
      std::shared_ptr<const desktop::compositor::Clip> clip;
      if (pins_ && found != pinned_.end()) {
        clip = co_await pins_->read(found->second);
      }
      history_.restored(id, clip);
      if (!clip) {
        answerClipboardHistory();
        (void)co_await forgetPinned(id);
        (void)co_await savePinned();
        co_return desktop::SystemCallError::kNotReady;
      }
    }
  }
  // A file list is offered again only as the program that copied it may offer it now; otherwise
  // what it holds besides goes, the paths' text among them.
  if (!co_await mayOfferAgain(id)) {
    entry = history_.find(id);
    if (auto clip = entry ? entry->data : nullptr) {
      struct Without {
        std::shared_ptr<const desktop::compositor::Clip> clip;
        desktop::compositor::ClipboardSummary summary;
      };
      auto leave = [clip] {
        std::vector<desktop::compositor::Clip::Format> formats;
        std::vector<std::string> kept;
        (void)clip->view([&](std::string_view bytes) {
          for (const auto &format : clip->formats()) {
            if (format.name != desktop::window::kClipboardFiles) {
              formats.push_back({format.name, 0, format.size});
              kept.emplace_back(bytes.substr(format.offset, format.size));
            }
          }
        });
        Without without;
        if (formats.empty()) {
          return without;
        }
        without.clip = desktop::compositor::Clip::make(
            formats,
            [&](uint8_t *to) {
              for (const auto &bytes : kept) {
                std::memcpy(to, bytes.data(), bytes.size());
                to += bytes.size();
              }
              return true;
            },
            nullptr);
        std::vector<std::pair<std::string_view, std::string_view>> summarized;
        for (size_t at = 0; at < formats.size(); ++at) {
          summarized.emplace_back(formats[at].name, kept[at]);
        }
        without.summary = desktop::compositor::summarize(summarized, false);
        return without;
      };
      auto without = clip->large() ? co_await clips_.run(std::move(leave)) : leave();
      if (!without.clip) {
        history_.remove(id);
        answerClipboardHistory();
        co_return desktop::SystemCallError::kNotReady;
      }
      history_.replace(id, std::move(without.clip), std::move(without.summary));
      desktop::base::logInfo("A copy's files were left out as it was used again: the program "
                             "that copied them may no longer offer them.");
    }
  }
  // After what was being copied as this was asked for, which would otherwise replace it.
  auto turn = co_await clipboardTurn_.lock();
  if (!history_.use(id)) {
    co_return history_.find(id) ? desktop::SystemCallError::kNotReady
                                : desktop::SystemCallError::kNotFound;
  }
  clipboardExpiry_ = 0;
  clipboardChanged();
  if (paste && into) {
    desktop::compositor::Event event;
    event.kind = desktop::compositor::Input::kPaste;
    insertInto(into, std::move(event));
  }
  co_return desktop::SystemCallError::kSuccess;
}

desktop::base::Async<desktop::SystemCallError> Screen::pinClipboardEntry(uint64_t id, bool pinned) {
  using Pinning = desktop::compositor::ClipboardHistory<desktop::compositor::Clip>::Pinning;
  auto turn = co_await pinning_.lock();
  switch (history_.pin(id, pinned)) {
  case Pinning::kDone:
    answerClipboardHistory();
    if (pinned && !pinned_.contains(id)) {
      (void)co_await keepPinned(id);
    } else if (!pinned) {
      (void)co_await forgetPinned(id);
    }
    (void)co_await savePinned();
    co_return desktop::SystemCallError::kSuccess;
  case Pinning::kNotFound:
    co_return desktop::SystemCallError::kNotFound;
  case Pinning::kRefused:
    co_return desktop::SystemCallError::kInvalid;
  case Pinning::kFull:
    co_return desktop::SystemCallError::kOutOfBounds;
  }
  co_return desktop::SystemCallError::kInvalid;
}

desktop::base::Async<desktop::SystemCallError> Screen::removeClipboardEntry(uint64_t id) {
  auto turn = co_await pinning_.lock();
  const auto *current = history_.current();
  auto wasCurrent = current && current->id == id;
  if (!history_.remove(id)) {
    co_return desktop::SystemCallError::kNotFound;
  }
  if (wasCurrent) {
    clipboardExpiry_ = 0;
    clipboardChanged();
  } else {
    answerClipboardHistory();
  }
  if (pinned_.contains(id)) {
    (void)co_await forgetPinned(id);
    (void)co_await savePinned();
  }
  co_return desktop::SystemCallError::kSuccess;
}

void Screen::clearClipboardHistory() {
  history_.clearUnpinned();
  answerClipboardHistory();
}

desktop::SystemCallError Screen::insertText(std::string_view text) {
  if (!desktop::text::valid(text)) {
    return desktop::SystemCallError::kIllegalSequence;
  }
  if (!desktop::window::insertable(text)) {
    return desktop::SystemCallError::kInvalid;
  }
  // Neither is the current window, so nothing would reach them, but the text would wait for them to
  // close.
  if (locked_ || trusted_) {
    return desktop::SystemCallError::kNotReady;
  }
  if (!current_) {
    return desktop::SystemCallError::kNotFound;
  }
  desktop::compositor::Event event;
  event.kind = desktop::compositor::Input::kText;
  event.text = text;
  // A window lending the keyboard has the focus as far as it knows, so it has the text at once.
  if (auto *lender = windowFor(seat_.lender())) {
    lender->post(event);
  } else {
    insertInto(current_, std::move(event));
  }
  return desktop::SystemCallError::kSuccess;
}

void Screen::insertInto(uint32_t window, desktop::compositor::Event event) {
  insertion_ = {window, monotonicNow() + 1'000'000, std::move(event)};
  deliverInsertion();
}

void Screen::deliverInsertion() {
  if (!insertion_.into) {
    return;
  }
  if (monotonicNow() >= insertion_.until) {
    insertion_ = {};
    return;
  }
  // Still on the launcher, or nothing yet: it waits.
  auto focused = seat_.focus();
  if (!focused || isHud(focused)) {
    return;
  }
  auto insertion = std::exchange(insertion_, {});
  if (rootOf(focused) != insertion.into) {
    return;
  }
  if (auto *service = windowFor(focused)) {
    service->post(insertion.event);
  }
}

desktop::base::Task Screen::expireClipboard() {
  if (!clipboardTimer_.valid()) {
    try {
      clipboardTimer_ = desktop::base::Timer::create();
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("The clipboard cannot expire what it holds: %s.", thrown.what());
      clipboardExpiring_ = false;
      co_return;
    }
  }
  while (clipboardExpiry_) {
    clipboardTimer_.set(desktop::base::Deadline(std::chrono::microseconds(clipboardExpiry_)));
    if (co_await desktop::base::Awaitable(executor_, clipboardTimer_.handle()) !=
        desktop::SystemCallError::kSuccess) {
      break;
    }
    if (clipboardExpiry_ && (monotonicNow() >= clipboardExpiry_)) {
      clipboardExpiry_ = 0;
      if (const auto *current = history_.current(); current && current->id == expiringEntry_) {
        history_.clear();
        clipboardChanged();
      }
    }
  }
  clipboardExpiring_ = false;
}

void Screen::tellClipboard() {
  auto *entry = entryFor(seat_.focus());
  if (!entry || locked_) {
    return;
  }
  const auto &program = drawerOf(*entry);
  auto found =
      std::ranges::find_if(clipboardTold_, [&](const auto &told) { return told.first == program; });
  if (found != clipboardTold_.end()) {
    if (found->second == clipboardGeneration_) {
      return;
    }
    clipboardTold_.erase(found);
  } else if (clipboardTold_.size() >= kMaximumTold) {
    clipboardTold_.erase(clipboardTold_.begin());
  }
  clipboardTold_.emplace_back(program, clipboardGeneration_);
  desktop::compositor::Event event;
  event.kind = desktop::compositor::Input::kClipboardChanged;
  entry->service->post(event);
}

bool Screen::takesFocus(uint32_t window) {
  const auto *entry = entryFor(window);
  if (!entry) {
    return false;
  }
  noteFocus();
  desktop::compositor::Activations::Opener opener{drawerSessionOf(*entry), entry->launchers,
                                                  entry->desktop};
  return activations_.takesFocus(opener, focusedSession_, monotonicNow());
}

void Screen::placeBehind(uint32_t window, const std::vector<uint32_t> &shownBefore) {
  auto *entry = entryFor(window);
  auto *workspace = workspaces_.holding(window);
  if (!entry || !workspace) {
    return;
  }
  if (workspace->layout.holds(window)) {
    // Its stack goes back to showing what it showed, and its tab asks for attention. Alone in a
    // stack of its own it is shown, without the focus.
    for (auto before : shownBefore) {
      auto tabs = workspace->layout.tabs(window);
      if ((before != window) && (std::ranges::find(tabs, before) != tabs.end())) {
        workspace->layout.select(before);
        entry->attention = true;
        break;
      }
    }
  } else if (workspace->floating.holds(window)) {
    if (auto focused = seat_.focus(); focused && workspace->floating.holds(focused)) {
      workspace->floating.raise(focused);
    }
  }
  // Fullscreen that it asked for, or that its application had there, would cover what has the
  // focus.
  if (workspace->fullScreen() == window) {
    workspace->fullScreen(0);
  }
}

bool Screen::showsLocked(uint32_t window) {
  const auto *entry = entryFor(window);
  return entry && (entry->lock || (entry->hud && entry->hudRequest.place ==
                                                     desktop::compositor::HudPlace::kLockedToast));
}

bool Screen::visible(uint32_t window) {
  const auto *entry = entryFor(window);
  if (!entry || entry->withdrawn || entry->hidden) {
    return false;
  }
  // A locked session shows the lock screen and the toast made for it alone, which show at no other
  // time.
  if (locked_ || showsLocked(window)) {
    return locked_ && showsLocked(window);
  }
  if (entry->hud || entry->trusted || entry->dragIcon) {
    return true;
  }
  if (workspaces_.holding(window) && !workspaces_.visible(window)) {
    return false;
  }
  // An output not in use shows nothing while it keeps its workspaces, as one dark for less than
  // kDarkHold does, unless it is the primary, which keeps them while it is the only one.
  auto key = outputOf(window);
  if (key != primaryKey() && !inUse(key)) {
    return false;
  }
  // A fullscreen window hides the rest of its own output.
  const auto *shown = workspaces_.shownOn(key);
  auto fullscreen = shown ? shown->fullScreen() : 0;
  return !fullscreen || under(window, fullscreen);
}

bool Screen::under(uint32_t window, uint32_t fullscreen) {
  if (belongsTo(window, fullscreen)) {
    return true;
  }
  // A modeless dialog's parent keeps the keyboard, and its own popups and dialogs, beneath it.
  const auto *entry = entryFor(fullscreen);
  return entry && entry->modeless && entry->parent && belongsTo(window, entry->parent);
}

void Screen::focus(uint32_t window) {
  if (const auto *entry = entryFor(window); entry && entry->modeless) {
    if (!entryFor(entry->parent)) {
      return;
    }
    window = entry->parent;
  }
  // Focusing another window on a fullscreen window's output leaves fullscreen there.
  auto *shown = workspaces_.shownOn(outputOf(window));
  if (auto fullscreen = shown ? shown->fullScreen() : 0;
      fullscreen && !under(window, fullscreen) && !isHud(window) && !trusted_) {
    shown->fullScreen(0);
    arrange(window);
    wake();
  }
  if (auto dialog = dialogOf(window)) {
    window = dialog;
  }
  if (auto *workspace = workspaces_.holding(window);
      workspace && raise(workspace->floating, window)) {
    arrange();
  }

  std::vector<Delivery> deliveries;
  seat_.focusOn(window, deliveries);
  deliver(deliveries);
  recursor();
  redecorate();
}

bool Screen::raise(desktop::compositor::Floating &floating, uint32_t window) {
  auto moved = floating.raise(window);
  for (const auto &entry : windows_) {
    if (entry.modeless && entry.parent == window) {
      moved |= floating.raise(entry.service->identifier());
    }
  }
  return moved;
}

bool Screen::resizeFloating(uint32_t window, uint32_t &width, uint32_t &height) {
  auto *entry = entryFor(window);
  if (entry == nullptr || isPanel(window) || overlayFor(window)) {
    return false;
  }

  auto *workspace = workspaces_.holding(window);
  if (workspace && workspace->fullScreen() == window) {
    // Keep the normal rectangle and preferred size while the client adapts to fullscreen.
    const auto &output = outputAt(workspace->output);
    width = desktop::compositor::logicalFor(output.scene.output().width, output.scale);
    height = desktop::compositor::logicalFor(output.scene.output().height - output.camera.height,
                                             output.scale);
    return true;
  }

  // The frame around that content, in logical units: the border on every side and the caption,
  // held to the area of the output it is on.
  using desktop::compositor::Frame;
  constexpr auto kBorder = Frame::kRing * Frame::kRings;
  const auto &bounds = workspace ? workspace->layout : layout();
  auto frameWidth = std::max(width + 2 * kBorder, Frame::kMinimumWidth);
  auto frameHeight = std::max(height + 2 * kBorder + Frame::kCaptionHeight, Frame::kMinimumHeight);
  frameWidth = std::min(frameWidth, std::max(bounds.width(), Frame::kMinimumWidth));
  frameHeight = std::min(frameHeight, std::max(bounds.height(), Frame::kMinimumHeight));
  entry->preferredWidth = frameWidth;
  entry->preferredHeight = frameHeight;

  // In whichever workspace holds it, shown or not. A window that went back to where its
  // application's last one floated keeps that area the first time, and is told the size it has.
  auto returned = std::exchange(entry->returned, false);
  if (workspace && workspace->floating.holds(window) && returned) {
    auto area = workspace->floating.areaOf(window);
    frameWidth = area.width;
    frameHeight = area.height;
  } else if (workspace && workspace->floating.holds(window) && entry->beside &&
             workspace->holds(entry->parent)) {
    // A modeless dialog shows what its parent chooses, so it covers as little of it as it can,
    // wherever the parent is now, until a person moves it or resizes it.
    auto &floating = workspace->floating;
    floating.reshape(window, desktop::compositor::besideArea(
                                 workspace->areaOf(entry->parent), frameWidth, frameHeight,
                                 bounds.width(), bounds.height(), kBesideGap));
    auto granted = floating.areaOf(window);
    frameWidth = granted.width;
    frameHeight = granted.height;
    arrange();
  } else if (workspace && workspace->floating.holds(window)) {
    auto &floating = workspace->floating;
    auto area = floating.areaOf(window);
    auto middleX = static_cast<int64_t>(area.x) + area.width / 2;
    auto middleY = static_cast<int64_t>(area.y) + area.height / 2;
    floating.reshape(window,
                     {static_cast<int32_t>(middleX - frameWidth / 2),
                      static_cast<int32_t>(middleY - frameHeight / 2), frameWidth, frameHeight});
    auto granted = floating.areaOf(window);
    frameWidth = granted.width;
    frameHeight = granted.height;
    arrange();
  }

  width = frameWidth - 2 * kBorder;
  height = frameHeight - 2 * kBorder - Frame::kCaptionHeight;
  return true;
}

Rectangle Screen::onScreen(uint32_t key, const Rectangle &area) const {
  using desktop::compositor::pixelsAt;
  using desktop::compositor::pixelsFor;
  auto reserved = static_cast<int32_t>(reservedOn(key));
  auto scale = outputAt(key).scale;
  return {pixelsAt(area.x, scale), pixelsAt(area.y + reserved, scale), pixelsFor(area.width, scale),
          pixelsFor(area.height, scale)};
}

void Screen::hint(uint32_t key, const Rectangle &area, uint64_t now) {
  for (uint32_t each = 0; each < outputs_.size(); ++each) {
    auto &scene = outputAt(each).scene;
    auto wanted = each == key ? area : Rectangle{};
    if (scene.hint() != wanted) {
      scene.hint(wanted, wanted.empty() ? 0 : now);
    }
  }
}

Rectangle Screen::floatAround(uint32_t window, int32_t x, int32_t y) {
  const auto *home = workspaces_.holding(window);
  const auto &layout = home ? home->layout : this->layout();
  auto width = std::max(layout.width() / 2, desktop::compositor::Frame::kMinimumWidth);
  auto height = std::max(layout.height() / 2, desktop::compositor::Frame::kMinimumHeight);
  if (const auto *entry = entryFor(window); entry && entry->preferredWidth) {
    width = entry->preferredWidth;
    height = entry->preferredHeight;
  }
  return floatingAt(width, height, x, y);
}

Rectangle Screen::floatingAt(uint32_t width, uint32_t height, int32_t x, int32_t y) {
  auto caption = static_cast<int32_t>(desktop::compositor::Frame::kCaptionHeight);
  auto left = std::max(0, x - static_cast<int32_t>(width / 2));
  auto top = std::max(0, y - caption / 2);
  return {left, top, width, height};
}

const desktop::compositor::WorkspaceTarget *
Screen::targetAt(uint32_t key, uint32_t window, int32_t x, int32_t y, Rectangle &shown) {
  auto panel = panelOn(key);
  const auto *entry = panel ? entryFor(panel) : nullptr;
  const auto &output = outputAt(key);
  auto height = panelHeightOn(output);
  if (!entry || workspaces_.shownOn(key)->fullScreen() || y >= static_cast<int32_t>(height) ||
      rootOf(window) == panel) {
    return nullptr;
  }
  const auto *target = workspaces_.targetAt(entry->targets, rootOf(window), x, y);
  if (target == nullptr) {
    return nullptr;
  }

  // Held inside the panel, and converted by its edges, so the target lines up with what the panel
  // drew there whatever the scale.
  using desktop::compositor::pixelsAt;
  auto scale = output.scale;
  auto area = target->area.meet(
      {0, 0, desktop::compositor::logicalCovering(output.scene.output().width, scale), height});
  auto left = pixelsAt(area.x, scale);
  auto top = pixelsAt(area.y, scale);
  shown = {left, top, static_cast<uint32_t>(pixelsAt(area.right(), scale) - left),
           static_cast<uint32_t>(pixelsAt(area.bottom(), scale) - top)};
  return target;
}

void Screen::holdOver(uint32_t window, uint32_t workspace) {
  auto deadline = spring_.hold(window, workspace, monotonicNow());
  if (!deadline) {
    return;
  }
  if (!springTimer_.valid()) {
    try {
      springTimer_ = desktop::base::Timer::create();
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("Could not make the workspace spring timer (%s); dragging a window "
                                "over a workspace does not show it.",
                                thrown.what());
      spring_.release();
      return;
    }
  }

  // Arming again moves a running wait to the new deadline.
  if (springWatching_) {
    springTimer_.set(desktop::base::Deadline(std::chrono::microseconds(deadline)),
                     std::chrono::microseconds(kSpringSlack));
    return;
  }
  springWatching_ = true;
  executor_.spawn(watchSpring());
}

desktop::base::Task Screen::watchSpring() {
  // Until the target held is forgotten, as moving off it or dropping the window does, or shown.
  while (auto deadline = spring_.deadline()) {
    springTimer_.set(desktop::base::Deadline(std::chrono::microseconds(deadline)),
                     std::chrono::microseconds(kSpringSlack));
    auto status = co_await desktop::base::Awaitable(executor_, springTimer_.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logWarning("Waiting to show a workspace failed with %ld.",
                                static_cast<long>(status));
      spring_.release();
      break;
    }
    uint32_t window = 0;
    if (auto workspace = spring_.due(monotonicNow(), window)) {
      springInto(window, workspace);
    }
  }
  springWatching_ = false;
}

void Screen::springInto(uint32_t window, uint32_t workspace) {
  auto position = workspaces_.find(workspace);
  const auto *from = workspaces_.holding(rootOf(window));
  if (seat_.dragged() != window || from == nullptr || position >= workspaces_.count() ||
      from == &workspaces_.all()[position]) {
    return;
  }
  workspaces_.at(position).fullScreen(0);
  sendWindow(window, position, true);
}

void Screen::toFloating(uint32_t window, const Rectangle &area) {
  auto *home = workspaces_.holding(window);
  if (home == nullptr) {
    return;
  }
  home->fullScreen(0);
  home->layout.remove(window);
  home->floating.add(window, area);
  workspaces_.floated(window, true);
  arrange(window, Motion::kEase);
  focus(window);
}

void Screen::toTiled(uint32_t window, const desktop::compositor::Drop &drop) {
  auto *home = workspaces_.holding(window);
  if (home == nullptr) {
    return;
  }
  home->fullScreen(0);
  home->floating.remove(window);
  if (!home->layout.drop(window, drop)) {
    home->layout.add(window, drop.beside);
  }
  workspaces_.floated(window, false);
  arrange(window, Motion::kEase);
  focus(window);
}

void Screen::arrange(uint32_t successor, Motion motion) {
  // Anything that moves a window, splits a stack or moves a divider arranges, so this is where a
  // change to the arrangement is noticed. The file compares before writing.
  arranged();

  std::vector<Placement> placements;
  // Only a scene composed on the GPU eases; the others place at once whatever this says.
  auto ease = motion == Motion::kEase && anyOnGpu() ? std::optional(monotonicNow()) : std::nullopt;
  using desktop::compositor::logicalFor;
  using desktop::compositor::pixelsAt;
  using desktop::compositor::pixelsFor;

  // Each output in use has its workspaces laid out for its area below its panel, a new one
  // showing a workspace of its own, or what its set of displays' record says; the built-in display
  // goes first, as the primary output. Then one no longer in use gives its workspaces to the
  // primary, which shows the one it showed if that held the focus. With none in use, the first
  // keeps its workspaces while dark.
  //
  // One dark for less than kDarkHold keeps its workspaces, hidden, so a display that comes back
  // within it changes nothing.
  auto generation = workspaces_.generation();
  auto now = monotonicNow();
  uint32_t followed = 0;
  // Where each display was placed, which a display joining its set's record can change.
  std::vector<std::optional<desktop::compositor::arrangement::Spot>> placed;
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    placed.push_back(workspaces_.placed(key));
  }
  auto anyInUse = false;
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    anyInUse = anyInUse || inUse(key);
  }
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    const auto &output = outputAt(key);
    if (!inUse(key) && (anyInUse || key != 0)) {
      continue;
    }
    auto width = logicalFor(output.scene.output().width, output.scale);
    auto height = logicalFor(output.scene.output().height, output.scale);
    if (workspaces_.shownOn(key)) {
      workspaces_.identify(key, output.identity);
      workspaces_.resize(key, width, height - reservedOn(key));
    } else if (!workspaces_.add(key, output.identity, width, height, output.builtIn)) {
      desktop::base::logWarning("Output %u has no workspace to show.", output.identifier);
    }
  }
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    const auto &output = outputAt(key);
    const auto *shown = workspaces_.shownOn(key);
    if (shown && !inUse(key) && (anyInUse || key != 0) &&
        (!output.darkSince || now >= output.darkSince + kDarkHold)) {
      followed = output.heldFocus ? shown->identifier : 0;
      workspaces_.remove(key, output.heldFocus);
    }
  }
  // The primary's area below the panel, which a change of primary moves.
  for (auto key : workspaces_.outputs()) {
    const auto &output = outputAt(key);
    workspaces_.resize(key, logicalFor(output.scene.output().width, output.scale),
                       logicalFor(output.scene.output().height, output.scale) - reservedOn(key));
    outputAt(key).scene.blacken(workspaces_.shownOn(key)->fullScreen() ? output.camera.height : 0);
  }
  // A display that just joined a set recorded with places goes where it was placed, as the
  // displays a machine starts with do, which were arranged before they joined.
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    if (workspaces_.placed(key) != placed[key]) {
      arrangeOutputs();
      break;
    }
  }
  // The workspace that came with the focus has it again.
  if (auto position = workspaces_.find(followed);
      followed && !successor && position < workspaces_.count()) {
    successor = focusIn(workspaces_.at(position));
  }
  if (workspaces_.generation() != generation) {
    // A record moving the focused window's workspace takes the current output with it.
    if (const auto *holding = workspaces_.holding(seat_.focus())) {
      workspaces_.focus(holding->output);
    }
    answerWorkspaces();
  }

  // An overlay whose screen shrank. Clamped again so a menu does not end up half off a resized
  // display.
  // A HUD surface is placed again, since the panel may have come or gone with a fullscreen window.
  for (auto &overlay : overlays_) {
    if (auto *entry = entryFor(overlay.window); entry && entry->hud) {
      // One over a window that went or left the screen closes, and stays where it was meanwhile.
      auto area = hudArea(entry->hudRequest, entry->output);
      if (area.empty()) {
        entry->service->close();
      } else {
        overlay.area = area;
      }
      continue;
    }
    if (const auto *entry = entryFor(overlay.window); entry && entry->trusted) {
      overlay.area = trustedArea(entry->trustedWidth, entry->trustedHeight, entry->output);
      continue;
    }
    overlay.area = hold(outputOf(overlay.window), overlay.area.x, overlay.area.y,
                        overlay.area.width, overlay.area.height);
  }

  for (auto &entry : windows_) {
    auto identifier = entry.service->identifier();
    auto key = outputOf(identifier);
    auto &output = outputAt(key);
    auto &scene = output.scene;
    auto scale = output.scale;
    auto width = logicalFor(scene.output().width, scale);
    auto height = logicalFor(scene.output().height, scale);
    auto reserved = reservedOn(key);

    // A window going to another output leaves the scene it was in for that output's.
    if (entry.placedOn != key) {
      auto &left = outputAt(entry.placedOn);
      left.scene.forget(identifier, onGpu(left) ? monotonicNow() : 0);
      entry.placedOn = key;
      scene.place(identifier, {}, {});
      services(entry, [&scene](WindowService &service) { service.moveTo(scene); });
    }

    auto *workspace = workspaces_.holding(identifier);
    auto tiled = workspace && workspace->layout.holds(identifier);
    auto area = workspace ? workspace->areaOf(identifier) : Rectangle{};
    // Tiles cover the workspace exactly, so a side of one not on its edge meets another's.
    auto shared = tiled ? desktop::compositor::Sides{area.x > 0, area.y > 0, area.right() < width,
                                                     area.bottom() < height - reserved}
                        : desktop::compositor::Sides{};
    area.y += reserved;
    // Overlays are placed in the logical units every output shares, and the rest within their
    // output's.
    auto inShared = false;
    if (entry.panelOutput) {
      // As wide as covers the output's last pixel, which a width rounded down would leave to the
      // wallpaper; the output crops what is past it.
      area = {0, 0, desktop::compositor::logicalCovering(scene.output().width, scale), reserved};
    } else if (const auto *overlay = overlayFor(identifier)) {
      // A menu follows its owner's icon, which a tab joining or leaving the stack moves. The owner
      // was made first, so this arrangement has already placed it.
      if (const auto *owner = entry.menu ? entryFor(entry.popupOwner) : nullptr) {
        auto placed = std::ranges::find_if(
            overlays_, [identifier](const Overlay &each) { return each.window == identifier; });
        placed->area = menuArea(key, anchorOf(entry, *owner), entry.menuWidth, entry.menuHeight);
      }
      area = overlay->area;
      inShared = true;
    }

    // Logical coordinates are converted to the output's own pixels here, which its scene draws in.
    // The frame is inset in pixels because pixelsFor(x) + pixelsFor(width) is not
    // pixelsFor(x + width): a content rectangle computed in logical units would not line up with
    // the border drawn around it. For the same reason a tile's edges are each converted, so that
    // neighbors meet without overlapping and each draws its own part of the splitter between them.
    // An overlay's area is in the shared logical units, so its corner goes through the shared pixel
    // space (overlayArea).
    // A tile on the workspace's right or bottom edge reaches the output's, past the whole logical
    // units the workspace was rounded down to.
    auto left = pixelsAt(area.x, scale);
    auto top = pixelsAt(area.y, scale);
    auto right = area.right() >= static_cast<int32_t>(width)
                     ? static_cast<int32_t>(scene.output().width)
                     : pixelsAt(area.right(), scale);
    auto bottom = area.bottom() >= static_cast<int32_t>(height)
                      ? static_cast<int32_t>(scene.output().height)
                      : pixelsAt(area.bottom(), scale);
    desktop::compositor::Bounds sceneFrame{
        inShared ? overlayArea(output, area)
        : tiled ? Rectangle{left, top, static_cast<uint32_t>(right - left),
                            static_cast<uint32_t>(bottom - top)}
                : Rectangle{left, top, pixelsFor(area.width, scale), pixelsFor(area.height, scale)},
        shared};
    auto fullscreen = workspace && workspace->fullScreen() == identifier;
    if (fullscreen) {
      // Use the physical output extent so fractional density cannot leave an uncovered edge. The
      // rows beside a camera are left black.
      sceneFrame = Rectangle{0, static_cast<int32_t>(output.camera.height), scene.output().width,
                             scene.output().height - output.camera.height};
    }
    // Equal rectangles give drawing and input the same undecorated content area.
    auto sceneContent = (fullscreen || entry.panelOutput || inShared)
                            ? static_cast<const Rectangle &>(sceneFrame)
                            : scene.frame().content(sceneFrame);
    // And in the space every output shares, for input and for placing popups.
    desktop::compositor::Bounds frame{toShared(output, sceneFrame), sceneFrame.shared};
    auto content = toShared(output, sceneContent);

    // A HUD surface is its output's panel's, and closes with it, and one that types into a window
    // closes once that has gone or is off screen.
    auto into = entry.hud ? entry.hudRequest.into : 0;
    if (entry.hud && !entry.withdrawn && (!panelOn(key) || (into && !visible(into)))) {
      entry.withdrawn = true;
      entry.service->close();
    }
    // A hidden popup waits to be shown again wherever its owner goes meanwhile, and is withdrawn
    // only with its owner.
    if (entry.popupOwner) {
      auto *owner = entryFor(entry.popupOwner);
      if (!owner || owner->withdrawn ||
          (!entry.hidden &&
           (owner->content != entry.popupOwnerContent ||
            entry.popupScale != outputAt(owner->placedOn).scale || !visible(entry.popupOwner)))) {
        entry.withdrawn = true;
        entry.service->close();
      }
    }
    entry.content = content;
    entry.ownContent = sceneContent;
    entry.ownFrame = sceneFrame;
    entry.surface = fullscreen                               ? Scene::Surface::kFlat
                    : entry.dragIcon                         ? Scene::Surface::kIcon
                    : entry.trusted                          ? Scene::Surface::kTrusted
                    : entry.panelOutput                      ? Scene::Surface::kPanel
                    : overlayFor(identifier)                 ? Scene::Surface::kPopup
                    : entry.parent && entryFor(entry.parent) ? Scene::Surface::kDialog
                    : !tiled                                 ? Scene::Surface::kFloating
                                                             : Scene::Surface::kFlat;
    if (entry.withdrawn) {
      if (seat_.focus() == identifier && entry.popupOwner) {
        if (auto next = successorOf(identifier)) {
          successor = next;
        }
      }
      scene.place(identifier, {}, {});
      continue;
    }

    // Converted back to logical units for the client, rounded down by logicalFor so a window is
    // never told it is larger than the memory it is about to receive. A tab waiting behind another
    // is configured as the one shown is, so showing it is immediate. The most content a floating
    // window may have is its output's area, as resizeFloating holds a size asked for.
    using desktop::compositor::Frame;
    constexpr auto kBorder = Frame::kRing * Frame::kRings;
    auto largestWidth = std::max(width, Frame::kMinimumWidth) - 2 * kBorder;
    auto largestHeight =
        std::max(height - reserved, Frame::kMinimumHeight) - 2 * kBorder - Frame::kCaptionHeight;
    entry.service->reconfigure(logicalFor(sceneContent.width, scale),
                               logicalFor(sceneContent.height, scale), scale, fullscreen,
                               {largestWidth, largestHeight, entry.resized});
    services(entry, [&](WindowService &service) { service.compose(compositionOf(output)); });

    // Its client hears when it comes on screen or goes off, so it can stop drawing what no one
    // sees. A popup's owner hiding withdraws it, so it hears neither.
    auto shown = visible(identifier);
    if (!entry.popupOwner && shown != entry.service->shown()) {
      desktop::compositor::Event event;
      event.kind = shown ? desktop::compositor::Input::kShown : desktop::compositor::Input::kHidden;
      entry.service->post(event);
    }

    // A hidden tab, workspace or fullscreen-excluded surface is in neither the scene nor the seat:
    // it is not drawn, and the pointer cannot reach it. A popup its client hid hands focus on as a
    // closing one does.
    if (!shown) {
      if (entry.hidden && seat_.focus() == identifier) {
        if (auto next = successorOf(identifier)) {
          successor = next;
        }
      }
      scene.place(identifier, {}, {});
      continue;
    }

    // A modeless dialog shades nothing, since its parent is not blocked.
    scene.place(identifier, sceneFrame, sceneContent, entry.surface,
                entry.surface == Scene::Surface::kDialog && !entry.modeless ? entry.parent : 0,
                entry.parent && isPanel(rootOf(identifier)), ease);
    if (entry.asleep) {
      blank(entry);
    }
    auto tabs = tiled && !fullscreen ? workspace->layout.tabs(identifier) : std::vector<uint32_t>{};
    if (tabs.size() < 2) {
      tabs.clear();
    }

    // Below the caption icon of this window's own tab, or at the content's corner without one, in
    // the shared pixel space.
    entry.menuAnchor = {content.x, content.y, 0, 0};
    if (sceneFrame != sceneContent) {
      auto index = static_cast<uint32_t>(std::ranges::find(tabs, identifier) - tabs.begin());
      auto count = tabs.empty() ? 1u : static_cast<uint32_t>(tabs.size());
      auto icon = scene.frame().iconOf(sceneFrame, count, index < count ? index : 0);
      auto caption = scene.frame().captionOf(sceneFrame);
      if (!icon.empty()) {
        entry.menuAnchor = toShared(output, {icon.x, caption.y, icon.width, caption.height});
      }
    }
    // A HUD surface is the panel's to the seat, so a press on the panel that takes focus from it
    // says it dismissed it, as one on an anchored popup's owner does.
    if (!entry.tooltip) {
      placements.push_back({identifier, frame, content, scale_, std::move(tabs),
                            dialogOf(identifier), entry.hud ? panelOn(key) : entry.popupOwner,
                            isDialog(identifier), entry.modeless, sharedArea(output),
                            entry.hud && entry.hudRequest.toast(), isPanel(identifier), into});
    }
  }

  // Floating windows go above the tree, in the order they were raised, and overlays above them.
  std::vector<uint32_t> top;
  auto toTop = [&top](uint32_t window) {
    std::erase(top, window);
    top.push_back(window);
  };
  for (auto key : workspaces_.outputs()) {
    for (auto window : workspaces_.shownOn(key)->floating.order()) {
      toTop(window);
    }
  }

  // Overlays go last in both orders, which is what makes them overlays. Drawing follows the scene's
  // order and pointing follows the seat's, and both favor the last entry; otherwise a window
  // created after an overlay would cover it, since place() puts new windows last.
  // HUD surfaces go above the other overlays, so a menu left open does not cover the launcher.
  for (const auto &overlay : overlays_) {
    if (!isHud(overlay.window)) {
      toTop(overlay.window);
    }
  }
  for (const auto &overlay : overlays_) {
    if (isHud(overlay.window)) {
      toTop(overlay.window);
    }
  }
  // The trusted window goes above everything, so nothing else can be drawn over it or take a press
  // meant for it.
  if (trusted_) {
    toTop(trusted_);
  }
  if (lockWindow_) {
    toTop(lockWindow_);
  }
  if (locked_) {
    for (const auto &overlay : overlays_) {
      if (overlay.window != lockWindow_ && showsLocked(overlay.window)) {
        toTop(overlay.window);
      }
    }
  }
  // A drag's icon goes above even that, under the pointer it follows.
  if (dragIcon_) {
    toTop(dragIcon_);
  }
  for (auto &output : outputs_) {
    output->scene.raise(top);
  }
  for (auto window : top) {
    auto found = std::ranges::find_if(
        placements, [window](const Placement &placement) { return placement.window == window; });
    if (found != placements.end()) {
      std::rotate(found, found + 1, placements.end());
    }
  }

  // The seat is updated last, since which window is under the pointer depends on where the windows
  // went.
  std::vector<Delivery> deliveries;
  // Focus taken from a window that went stays on the output a person is working on.
  seat_.place(std::move(placements), deliveries, successor,
              sharedArea(outputAt(workspaces_.current())));
  deliver(deliveries);

  // Then the frames and cursor, since the active window, the button under the pointer and the edge
  // it is on all come from what the seat just decided.
  drawn_ = seat_.pointing();
  redecorate();
  recursor();

  // What the panel shows of the windows: how many each workspace holds, and the current one.
  countWindows();
  noticeCurrent();
  placeHighlight();
  noticeOutputs();
  followDisplayHolders();
}

void Screen::redecorate() {
  // Only a scene composed on the GPU animates a caption; the others draw it at once.
  auto now = anyOnGpu() ? monotonicNow() : 0;
  auto active = seat_.active();
  for (auto &entry : windows_) {
    auto identifier = entry.service->identifier();

    Chrome chrome;
    chrome.title = captionTitle(entry);
    chrome.icon = entry.icon;
    // A modeless dialog is never focused, so its caption is active with its parent's.
    chrome.active =
        identifier == active || (entry.modeless && entry.parent && entry.parent == active);
    chrome.hovered = identifier == drawn_.window ? drawn_.hovered : Part::kNone;
    chrome.pressed = identifier == drawn_.window ? drawn_.pressed : Part::kNone;
    chrome.tab = identifier == drawn_.window ? drawn_.tab : 0;

    // A stack's caption names every window in it, and marks a tab that opened behind until it is
    // shown.
    const auto *workspace = workspaces_.holding(identifier);
    chrome.floating = workspace && workspace->floating.holds(identifier);
    chrome.status = statuses_.markOf(identifier);
    chrome.dialog = isDialog(identifier);
    if (entry.attention && workspace && workspace->layout.shown(identifier)) {
      entry.attention = false;
    }
    if (auto tabs = workspace ? workspace->layout.tabs(identifier) : std::vector<uint32_t>{};
        tabs.size() > 1) {
      for (uint32_t index = 0; index < tabs.size(); ++index) {
        auto *other = entryFor(tabs[index]);
        chrome.tabs.push_back(other ? captionTitle(*other) : std::string());
        chrome.tabIcons.push_back(other ? other->icon : nullptr);
        chrome.statuses.push_back(statuses_.markOf(tabs[index]));
        chrome.attention.push_back(other && other->attention &&
                                   !workspace->layout.shown(tabs[index]));
        if (tabs[index] == identifier) {
          chrome.selected = index;
        }
      }
    }

    outputAt(entry.placedOn).scene.decorate(identifier, chrome, now);
  }

  rankPrograms();
}

void Screen::rankPrograms() {
  // Each program with a window, once, and the process its windows' buffers are charged to, which
  // is the one ranked. The compositor's own windows have no session and are not ranked.
  std::vector<desktop::compositor::Bands::Program> programs;
  auto active = seat_.active();
  for (auto &entry : windows_) {
    if (!entry.session || entry.tooltip || entry.dragIcon) {
      continue;
    }
    auto identifier = entry.service->identifier();
    auto found =
        std::ranges::find(programs, entry.session, &desktop::compositor::Bands::Program::session);
    if (found == programs.end()) {
      programs.push_back({entry.session, false, false});
      found = programs.end() - 1;
    }
    found->focused |= identifier == active;
    found->shown |= visible(identifier) || (!locked_ && used(identifier));
    if (auto &payer = entry.service->payer(); payer && !rankedPayers_.contains(entry.session)) {
      rankedPayers_.emplace(entry.session, payer);
    }
  }

  auto now = monotonicNow();
  for (auto [session, band] : bands_.update(programs, now)) {
    auto payer = rankedPayers_.find(session);
    if (payer == rankedPayers_.end()) {
      continue;
    }
    auto error = desktop::base::processSetBand(
        payer->second->handle(), desktop::ProcessBandSource::kWindows,
        static_cast<desktop::ProcessBand>(band), desktop::base::systemHandle());
    if ((error != desktop::SystemCallError::kSuccess) &&
        (error != desktop::SystemCallError::kPeerClosed) && !std::exchange(bandRefused_, true)) {
      desktop::base::logWarning("Programs could not be ranked for memory: %ld.",
                                static_cast<long>(error));
    }
    if (band == desktop::compositor::Bands::Band::kNone) {
      rankedPayers_.erase(payer);
    }
  }

  if (bands_.nextDue() && !bandsArmed_) {
    if (!bandsTimer_.valid()) {
      try {
        bandsTimer_ = desktop::base::Timer::create();
      } catch (const std::exception &thrown) {
        desktop::base::logWarning("Could not make the program band timer (%s); hidden programs "
                                  "are not marked long hidden.",
                                  thrown.what());
        return;
      }
    }
    bandsArmed_ = true;
    executor_.spawn(wakeBands());
  }
}

desktop::base::Task Screen::wakeBands() {
  // Woken by the earliest program due, or earlier if that one shows again; another hidden since
  // is due later, so it waits for a later wakeup.
  while (auto due = bands_.nextDue()) {
    bandsTimer_.set(desktop::base::Deadline(std::chrono::microseconds(due)),
                    std::chrono::seconds(1));
    auto status = co_await desktop::base::Awaitable(executor_, bandsTimer_.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logWarning("Waiting to mark hidden programs failed with %ld.",
                                static_cast<long>(status));
      break;
    }
    rankPrograms();
  }
  bandsArmed_ = false;
}

const std::string &Screen::captionTitle(Entry &entry) {
  const auto &title = entry.service->title();
  if (entry.caption == title) {
    return entry.caption;
  }
  const auto &text = outputAt(entry.placedOn).title;
  if (title.empty() || !text || (titleFontLoaded_ && text->covers(title))) {
    entry.caption = title;
  } else if (!std::exchange(loadingTitles_, true)) {
    executor_.spawn(loadTitles());
  }
  return entry.caption;
}

desktop::base::Task Screen::loadTitles() {
  for (;;) {
    std::vector<uint32_t> windows;
    std::vector<std::string> titles;
    for (const auto &entry : windows_) {
      if (const auto &title = entry.service->title(); entry.caption != title) {
        windows.push_back(entry.service->identifier());
        titles.push_back(title);
      }
    }
    if (windows.empty() && titleFontLoaded_) {
      break;
    }
    co_await pictures_.run([family = titleFamily_, font = appearance_.caption, scale = scale_,
                            titles] { loadFontsOf(titles, family, font, scale); });
    titleFontLoaded_ = true;
    for (size_t index = 0; index < windows.size(); ++index) {
      if (auto *entry = entryFor(windows[index])) {
        entry->caption = std::move(titles[index]);
      }
    }
    redecorate();
    wake();
  }
  loadingTitles_ = false;
}

// Reads the mode and framebuffer once at startup. A free function because it runs before there is a
// Screen.
desktop::base::Task readMode(desktop::base::Executor &executor,
                             desktop::rpc::Output::Client &display, uint32_t &width,
                             uint32_t &height, uint32_t &stride, uint32_t &generation,
                             desktop::PagesetHandle &pages) {
  auto mode = co_await display.modeRequest().send();
  if (mode.ok()) {
    width = mode.results().getWidth();
    height = mode.results().getHeight();
    stride = mode.results().getStride();
    generation = mode.results().getGeneration();

    auto frame = co_await display.frameRequest().send();
    if (frame.ok()) {
      pages = frame.handles.pages.release();
    }
  }

  executor.stop();
}

bool Screen::attach(desktop::rpc::Output::Client &display, uint32_t identifier,
                    std::string connector) {
  out().identifier = identifier;
  out().connector = std::move(connector);
  // Before the display, since a missing family only means captions without text, not a failure.
  // Chosen once here rather than per mode, since a resize only sizes the text again.
  titleFamily_ =
      desktop::ui::installedFamily(appearance_.caption, desktop::ui::Appearance{}.caption);
  panelHeight_ = panelHeightFor(appearance_);

  // Likewise for the pictures: an unreadable set leaves frames without glyphs and no pointer, and
  // Icons::open has logged why.
  windowIcons_ = desktop::drawing::Icons::open(desktop::icons::window::kSet);
  if (auto cursors = desktop::drawing::Icons::open(desktop::icons::cursors::kSet)) {
    for (size_t index = 0; index < cursors->count(); ++index) {
      auto name = cursors->name(index);
      if (auto icon = cursors->find(name)) {
        cursors_.emplace(name, Scene::Cursor(std::move(*icon)));
      }
    }
  }

  desktop::PagesetHandle pages;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;

  executor_.spawn(readMode(executor_, display, width, height, stride, out().generation, pages));
  executor_.run();

  if (!pages.isValid()) {
    desktop::base::logError("The display returned no framebuffer.");
    return false;
  }
  if (!map(out(), pages)) {
    return false;
  }

  // Made once here, then again only for a new scale or caption font; see retitle().
  out().title = openTitle(titleFamily_, appearance_.caption, out().scale);
  if (out().title && !std::exchange(loadingTitles_, true)) {
    executor_.spawn(loadTitles());
  }
  return resize(width, height, stride);
}

// The display's framebuffer, sized for its largest mode rather than the current one. Mapped once; a
// resize moves the mode within this memory, so the screen never moves.
bool Screen::map(Output &output, desktop::PagesetHandle pages) {
  try {
    output.frame = desktop::base::Pageset(pages);
    output.extent = output.frame.size();
    output.mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, output.extent);
    output.pixels = reinterpret_cast<uint32_t *>(
        output.mapping.map(output.frame, output.extent, desktop::MemoryPermissions::kReadWrite,
                           desktop::MemoryCache::kWriteBack, 0, output.mapping.start()));
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not map output %u's framebuffer: %s.", output.identifier,
                            thrown.what());
    return false;
  }
  return true;
}

bool Screen::resize(uint32_t width, uint32_t height, uint32_t stride) {
  return resize(out(), width, height, stride);
}

bool Screen::resize(Output &output, uint32_t width, uint32_t height, uint32_t stride) {
  if (width == 0 || height == 0 || static_cast<size_t>(stride) * height > output.extent) {
    desktop::base::logError("A %ux%u mode of stride %u does not fit output %u's framebuffer.",
                            width, height, stride, output.identifier);
    return false;
  }

  // A swapchain is the size its output had when its backend opened, so another is opened at the
  // new size.
  if (onGpu(output) && (width != output.gpu->width() || height != output.gpu->height())) {
    stopGpu(output, "the display is now " + std::to_string(width) + "x" + std::to_string(height),
            Leaving::kReopening);
  }

  output.composing = compositionSpaceOf(output);
  auto surface =
      desktop::drawing::wrapRaster({output.pixels, width, height, stride}, output.composing);
  if (!surface) {
    desktop::base::logError("A %ux%u mode of stride %u cannot be drawn into.", width, height,
                            stride);
    return false;
  }
  output.surface = std::move(surface);
  output.stride = stride;

  // An output lit, or lit again at another size, composes on the GPU where the outputs do, unless
  // it is waiting to try again after leaving it, or gave up, or its display is dark, when
  // rejoinGpu brings it there once the display lights.
  if (joinsGpu(output)) {
    std::string why;
    if (openGpu(output, width, height, why)) {
      auto wide = desktop::display::color::wide(output.color);
      desktop::base::logInfo("Output %u (%s) composes on the GPU%s%s.", output.identifier,
                             output.connector.c_str(),
                             output.hdr ? ", for HDR"
                             : wide     ? ", in its display's own primaries"
                                        : "",
                             !output.hdr && !wide    ? ""
                             : output.gpu->tenBits() ? " in ten bits"
                                                     : " in eight bits");
      auto key = keyOf(output);
      for (auto &entry : windows_) {
        if (entry.placedOn == key) {
          services(entry, [](WindowService &service) { service.reshow(); });
        }
      }
    } else {
      desktop::base::logInfo("Output %u (%s) composes on the CPU: %s.", output.identifier,
                             output.connector.c_str(), why.c_str());
    }
  }

  if (!output.title) {
    output.title = openTitle(titleFamily_, appearance_.caption, output.scale);
  }
  output.scene.attach({width, height, output.scale}, output.title.get(), windowIcons_.get(),
                      appearance_.colors);
  rewallpaper(output);
  // The cursor is drawn again at the new scale and in the new composition space, the display's
  // picture of it included, and its hot spot moves within that picture.
  showCursorPicture(output);
  output.cursorPlane.imageChanged();
  if (primary(output)) {
    auto area = sharedArea(output);
    seat_.attach(area.width, area.height, scale_);
  }
  // Where the outputs sit decides where their windows go.
  arrangeOutputs();
  arrange();
  cursorChanged(false);
  wake(output);
  return true;
}

// The primary output first, then the others in the order they were lit, each where the record of
// the set of displays put it, in the pixels the outputs share. One placed nowhere, as a display not
// seen with these before, goes to the right of the others, its top level with theirs.
void Screen::arrangeOutputs() {
  // What was being selected may be on an output that went, or of another size now.
  cancelSelecting();
  namespace arrangement = desktop::compositor::arrangement;
  std::vector<uint32_t> keys;
  if (primaryKey() < outputs_.size() && inUse(primaryKey())) {
    keys.push_back(primaryKey());
  }
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    if (inUse(key) && key != primaryKey()) {
      keys.push_back(key);
    }
  }
  std::vector<arrangement::Display> displays;
  for (auto key : keys) {
    auto area = sharedArea(outputAt(key));
    std::optional<arrangement::Spot> wanted;
    if (auto at = workspaces_.placed(key)) {
      wanted =
          arrangement::Spot{desktop::compositor::pixelsFor(static_cast<uint32_t>(at->x), scale_),
                            desktop::compositor::pixelsFor(static_cast<uint32_t>(at->y), scale_)};
    }
    displays.push_back({area.width, area.height, wanted});
  }
  auto spots = arrangement::arrange(displays);
  std::vector<Rectangle> areas;
  for (size_t index = 0; index < keys.size(); ++index) {
    auto &output = outputAt(keys[index]);
    output.x = static_cast<uint32_t>(spots[index].x);
    output.y = static_cast<uint32_t>(spots[index].y);
    areas.push_back(sharedArea(output));
  }
  seat_.extend(std::move(areas));
  if (seat_.placed() && !seat_.relativeOwner()) {
    placeCursor();
  }
  noticeOutputs();
}

void Screen::placeCursor() {
  auto x = static_cast<uint32_t>(std::max(seat_.cursorX(), 0));
  auto y = static_cast<uint32_t>(std::max(seat_.cursorY(), 0));
  for (uint32_t key = 0; key < outputs_.size(); ++key) {
    auto *output = outputs_[key].get();
    if (!inUse(key)) {
      output->scene.hideCursor();
      continue;
    }
    auto area = sharedArea(*output);
    if ((x >= area.x) && (x < area.x + area.width) && (y >= area.y) && (y < area.y + area.height)) {
      output->scene.placeCursor(toOwn(*output, static_cast<int32_t>(x - output->x)),
                                toOwn(*output, static_cast<int32_t>(y - output->y)));
    } else {
      output->scene.hideCursor();
    }
  }
}

void Screen::showCursorPicture(Output &output) {
  if (shownPicture_) {
    output.scene.setCursor(*shownPicture_);
  } else if (auto found = cursors_.find(shown_); found != cursors_.end()) {
    output.scene.setCursor(found->second);
  } else {
    output.scene.setCursor(std::optional<Scene::Cursor>());
  }
}

void Screen::retitle() {
  for (auto &output : outputs_) {
    output->title = openTitle(titleFamily_, appearance_.caption, output->scale);
    if (output->active && output->surface) {
      const auto &area = output->scene.output();
      resize(*output, area.width, area.height, output->stride);
    }
  }
}

void Screen::rewallpaper(Output &output) {
  const auto &wallpaper = appearance_.wallpaper;
  if (wallpaper.image.empty()) {
    wallpaperPath_.clear();
    wallpaperFile_.reset();
    if (output.wallpaper) {
      output.wallpaper.reset();
      output.scene.setWallpaper(nullptr);
    }
    return;
  }

  // A picture that will not decode is not tried again until the path, placement, color or output
  // changes.
  const auto &area = output.scene.output();
  WantedWallpaper wanted{wallpaper.image, area.width,          area.height,
                         area.scale,      wallpaper.placement, appearance_.colors.desktop};
  if (output.wallpaper == wanted) {
    return;
  }
  output.wallpaper = wanted;
  if (!output.display) {
    showWallpaper(output, composed(wanted, nullptr));
  } else if (!output.composingWallpaper) {
    output.composingWallpaper = true;
    executor_.spawn(composeWallpaper(output));
  }
}

desktop::base::Task Screen::composeWallpaper(Output &output) {
  // What is wanted can change while one is composed, as it does while a person drags a color, and
  // only the last is shown.
  while (output.wallpaper) {
    auto wanted = *output.wallpaper;
    auto file = wallpaperPath_ == wanted.image ? wallpaperFile_ : nullptr;
    auto made = co_await pictures_.run([wanted, file] { return composed(wanted, file); });
    if (output.wallpaper == wanted) {
      showWallpaper(output, std::move(made));
      wake(output);
      break;
    }
  }
  output.composingWallpaper = false;
}

Screen::ComposedWallpaper Screen::composed(const WantedWallpaper &wanted, sk_sp<SkData> file) {
  ComposedWallpaper made;
  made.file = file ? std::move(file) : desktop::compositor::readWallpaper(wanted.image, made.why);
  if (made.file) {
    made.picture = desktop::compositor::composeWallpaper(
        made.file, {wanted.width, wanted.height, wanted.scale}, wanted.placement, wanted.color,
        made.why);
  }
  return made;
}

void Screen::showWallpaper(Output &output, ComposedWallpaper composed) {
  wallpaperPath_ = output.wallpaper->image;
  wallpaperFile_ = std::move(composed.file);
  if (!wallpaperFile_) {
    desktop::base::logError("Could not read the wallpaper %s (%s); showing the desktop color.",
                            wallpaperPath_.c_str(), composed.why.c_str());
    output.wallpaper.reset();
  } else if (!composed.picture) {
    desktop::base::logError("Could not show the wallpaper %s: %s; showing the desktop color.",
                            wallpaperPath_.c_str(), composed.why.c_str());
  }
  output.scene.setWallpaper(std::move(composed.picture));
}

bool Screen::rescale(uint32_t scale) {
  if ((scale == scale_) || !valid()) {
    return true;
  }

  // The shared space changes with it, so every output is done again, and those that follow it take
  // it.
  scale_ = scale;
  for (auto &output : outputs_) {
    output->scale = scaleFor(*output);
  }
  retitle();
  return true;
}

uint32_t Screen::scaleFor(const Output &output) const {
  desktop::compositor::DisplayFacts facts;
  facts.fromSize = desktop::compositor::scaleFromSize(
      output.mode.width, output.mode.height, output.widthMillimeters, output.heightMillimeters,
      output.builtIn, output.camera.height != 0);
  if (chosenScale_ && !output.identity.empty()) {
    facts.chosen = chosenScale_(output.identity);
  }
  facts.fromPixels =
      desktop::compositor::scaleFromPixels(output.mode.width, output.mode.height, scale_);
  return desktop::compositor::displayScale(facts);
}

namespace {
// Where display profiles are, the user volume's before the system's (see services/storage.md).
constexpr const char *kProfileDirectories[] = {"/User/Color/", "/Desktop/Color/"};
constexpr size_t kLargestProfile = 4 << 20;

// A file's bytes, or nothing if it cannot be read or is larger than `most`.
std::optional<std::vector<uint8_t>> readFile(const std::string &path, size_t most) {
  auto *file = fopen(path.c_str(), "rb");
  if (!file) {
    return std::nullopt;
  }
  std::vector<uint8_t> bytes;
  uint8_t block[16384];
  for (size_t read; (read = fread(block, 1, sizeof(block), file)) > 0;) {
    bytes.insert(bytes.end(), block, block + read);
    if (bytes.size() > most) {
      fclose(file);
      return std::nullopt;
    }
  }
  fclose(file);
  return bytes;
}
} // namespace

// A name with a slash is a path; any other is looked for in /User/Color and then /Desktop/Color.
const std::variant<desktop::display::color::Characterization, std::string> &
Screen::profileNamed(const std::string &name) const {
  if (auto found = profiles_.find(name); found != profiles_.end()) {
    return found->second;
  }
  std::vector<std::string> paths;
  if (name.find('/') != std::string::npos) {
    paths.push_back(name);
  } else {
    for (const auto *directory : kProfileDirectories) {
      paths.push_back(directory + name);
    }
  }
  std::variant<desktop::display::color::Characterization, std::string> read =
      std::string("no file of that name in /User/Color or /Desktop/Color can be read");
  for (const auto &path : paths) {
    if (auto bytes = readFile(path, kLargestProfile)) {
      read = desktop::compositor::profile::read(*bytes, name);
      break;
    }
  }
  if (const auto *why = std::get_if<std::string>(&read)) {
    desktop::base::logWarning("The display profile %s is not used: %s.", name.c_str(),
                              why->c_str());
  }
  return profiles_.emplace(name, std::move(read)).first->second;
}

Screen::DisplayFacts Screen::factsOf(const Output &output) {
  return {output.identity, output.edidColor, output.emulated};
}

desktop::display::color::Characterization Screen::colorFor(const DisplayFacts &display) const {
  auto chosen =
      chosenColor_ && !display.identity.empty() ? chosenColor_(display.identity) : std::string();
  auto named = desktop::display::color::namedFrom(chosen);
  if (!named && !chosen.empty() && (chosen != "automatic")) {
    if (const auto *profile =
            std::get_if<desktop::display::color::Characterization>(&profileNamed(chosen))) {
      return *profile;
    }
  }
  return desktop::display::color::characterize(display.edidColor ? &*display.edidColor : nullptr,
                                               display.emulated, named);
}

Screen::Hdr Screen::hdrFor(const DisplayFacts &display) const {
  using namespace desktop::display::color;
  auto takes = display.edidColor ? hdrOf(*display.edidColor) : std::nullopt;
  auto chosen = chosenHdr_ && !display.identity.empty() ? chosenHdr_(display.identity)
                                                        : desktop::compositor::ChosenHdr{};
  Hdr hdr;
  hdr.display = takes.value_or(HdrDisplay{});
  hdr.range = rangeOf(hdr.display, chosen.white.value_or(kOrdinaryWhite));
  return hdr;
}

desktop::display::color::Characterization Screen::shownAs(const Output &output) {
  using namespace desktop::display::color;
  if (!output.hdr) {
    return output.color;
  }
  Characterization shown;
  shown.source = Source::kEdid;
  shown.primaries = output.hdr->display.primaries;
  shown.named = shown.primaries == kDisplayP3 ? std::optional(Named::kDisplayP3) : std::nullopt;
  return shown;
}

void Screen::applyColor(Output &output, const desktop::display::color::Characterization &color) {
  if (color != output.color) {
    output.color = color;
    desktop::base::logInfo("Output %u (%s) shows %s.", output.identifier, output.connector.c_str(),
                           desktop::display::color::describe(color).c_str());
  }
  recolor(output);
}

sk_sp<SkColorSpace> Screen::compositionSpaceOf(const Output &output) const {
  using namespace desktop::display::color;
  using desktop::compositor::description::displaySpaceOf;
  if (output.hdr) {
    if (auto space = desktop::compositor::description::hdrSpaceOf(output.hdr->display.primaries,
                                                                  output.hdr->range.headroom())) {
      return space;
    }
  }
  if (output.extended) {
    if (auto space = displaySpaceOf(output.color, {1, 1, 1},
                                    desktop::compositor::PanelHeadroom::kRange.headroom())) {
      return space;
    }
  }
  if (output.colorTransform) {
    if (wide(output.color)) {
      if (auto space = displaySpaceOf(output.color, {1, 1, 1})) {
        return space;
      }
    }
    return SkColorSpace::MakeSRGB();
  }
  auto gains = nightKelvin_ != kNeutralKelvin ? nightGains(output.color.primaries, nightKelvin_)
                                              : std::array<double, 3>{1, 1, 1};
  if (auto space = displaySpaceOf(output.color, gains)) {
    return space;
  }
  return SkColorSpace::MakeSRGB();
}

// The preferred space is what the output composes in, unwarmed and in ordinary range: the display's
// own where the output composes in it, and otherwise sRGB.
desktop::compositor::WindowService::Composition Screen::compositionOf(const Output &output) const {
  using namespace desktop::display::color;
  desktop::compositor::WindowService::Composition composition;
  composition.space = output.composing;
  auto color = shownAs(output);
  if (output.colorTransform ? wide(color) : !(color.primaries == kSrgb)) {
    composition.preferred = desktop::compositor::description::displaySpaceOf(color, {1, 1, 1});
  }
  if (composition.preferred) {
    composition.named = color.named;
    composition.primaries = color.primaries;
  }
  if (output.hdr) {
    composition.headroom = static_cast<float>(output.hdr->range.headroom());
    composition.range = composition.room = composition.headroom;
  } else {
    using desktop::compositor::PanelHeadroom;
    composition.headroom = static_cast<float>(PanelHeadroom::offered(panelOf(output)));
    if (output.extended) {
      composition.range = static_cast<float>(PanelHeadroom::kRange.headroom());
      composition.room = static_cast<float>(output.headroom.now());
    }
  }
  // A mode reports its slowest rate only where it is lit with variable refresh.
  composition.refreshMillihertz = output.mode.refreshMillihertz;
  composition.slowestRefreshMillihertz = output.mode.minimumRefreshMillihertz
                                             ? output.mode.minimumRefreshMillihertz
                                             : output.mode.refreshMillihertz;
  return composition;
}

void Screen::composeWindows(Output &output) {
  auto key = keyOf(output);
  auto composition = compositionOf(output);
  for (auto &entry : windows_) {
    if (entry.placedOn == key) {
      services(entry, [&](WindowService &service) { service.compose(composition); });
    }
  }
}

void Screen::recolor(Output &output) {
  sendColor(output);
  if (!output.surface) {
    return;
  }
  auto space = compositionSpaceOf(output);
  if (SkColorSpace::Equals(space.get(), output.composing.get())) {
    return;
  }
  // A swapchain is opened for a space and the depth it needs, so another is opened for a new one,
  // as for a new size, except where HDR goes on at another range, as while its white is being
  // chosen.
  if (onGpu(output) && !(output.hdr && output.gpu->setSpace(space))) {
    const auto &area = output.scene.output();
    stopGpu(output, "it composes in another color space now", Leaving::kReopening);
    resize(output, area.width, area.height, output.stride);
    composeWindows(output);
    cursorChanged(true);
    return;
  }
  composeIn(output, std::move(space));
}

void Screen::composeIn(Output &output, sk_sp<SkColorSpace> space) {
  const auto &area = output.scene.output();
  auto surface =
      desktop::drawing::wrapRaster({output.pixels, area.width, area.height, output.stride}, space);
  if (!surface) {
    return;
  }
  output.composing = std::move(space);
  output.surface = std::move(surface);
  output.scene.damage({0, 0, area.width, area.height});
  composeWindows(output);
  // The display's cursor is drawn in the space too.
  cursorChanged(true);
  wake(output);
}

Screen::Conversion Screen::conversionOf(const Output &output) const {
  return {output.color, output.hdr, nightKelvin_,
          output.extended ? std::optional(output.headroom.now()) : std::nullopt};
}

void Screen::sendColor(Output &output) {
  auto wanted = conversionOf(output);
  if (!output.colorTransform || !output.display || held(output) || (output.colorSent == wanted)) {
    return;
  }
  output.colorSent = wanted;
  // Only where an easing ends, so it is not logged for every step.
  auto announce =
      (nightKelvin_ == desktop::display::color::kNeutralKelvin) || (nightKelvin_ == night_.kelvin);
  executor_.spawn(convertColor(output.identifier, std::move(wanted), announce));
}

namespace {
void setMatrix(::ColorTransform::Builder transform, const desktop::display::color::Matrix &matrix) {
  auto numbers = transform.initMatrix(12);
  for (unsigned row = 0; row < 3; ++row) {
    for (unsigned column = 0; column < 3; ++column) {
      numbers.set(row * 4 + column, static_cast<float>(matrix.rows[row][column]));
    }
    numbers.set(row * 4 + 3, 0);
  }
}

// Fills `transform` for an output that is not lit in HDR, and returns its matrix, or nothing where
// it converts nothing. sRGB is decoded to linear light, converted to the display's primaries
// keeping white white, warmed by the night light's gains, and encoded with sRGB's curve again,
// which is how the display is taken to respond (see Characterizing a display). A display taken as
// sRGB, with the night light off, is given no conversion at all.
std::optional<desktop::display::color::Matrix>
fillConversion(::ColorTransform::Builder transform,
               const desktop::display::color::Characterization &color, double kelvin) {
  using desktop::display::color::kSrgb;
  // A wide output composes in the display's own primaries, so only the night light's gains are left
  // for the matrix; a standard one composes in sRGB.
  auto wide = desktop::display::color::wide(color);
  auto matrix = wide ? std::optional(desktop::display::color::Matrix::identity())
                     : desktop::display::color::conversion(kSrgb, color);
  auto warm = kelvin != desktop::display::color::kNeutralKelvin;
  if (matrix && warm) {
    auto gains = desktop::display::color::nightGains(color.primaries, kelvin);
    for (size_t row = 0; row < 3; ++row) {
      for (auto &coefficient : matrix->rows[row]) {
        coefficient *= gains[row];
      }
    }
  }
  if (!matrix || !((color.primaries != kSrgb) || warm || color.curve || wide)) {
    return std::nullopt;
  }
  transform.initDegamma().setSrgb();
  if (color.curve) {
    auto table = transform.initRegamma().initTable(static_cast<unsigned>(color.curve->size()));
    for (unsigned index = 0; index < table.size(); ++index) {
      table.set(index, (*color.curve)[index]);
    }
  } else {
    transform.initRegamma().setSrgb();
  }
  setMatrix(transform, *matrix);
  return matrix;
}

// The same for an output lit in HDR, which composes in `display`'s primaries on sRGB's curve
// carried on to the range's headroom: decoded to linear light, warmed, converted to BT.2020's
// primaries, which HDR10 is in, and encoded as the luminances the display is to show.
std::optional<desktop::display::color::Matrix>
fillConversion(::ColorTransform::Builder transform,
               const desktop::display::color::HdrDisplay &display,
               const desktop::display::color::HdrRange &range, double kelvin) {
  using namespace desktop::display::color;
  auto matrix = conversion(display.primaries, kBt2020);
  if (!matrix) {
    return std::nullopt;
  }
  if (kelvin != kNeutralKelvin) {
    auto gains = nightGains(display.primaries, kelvin);
    for (auto &row : matrix->rows) {
      for (size_t column = 0; column < 3; ++column) {
        row[column] *= gains[column];
      }
    }
  }
  transform.initDegamma().setExtendedSrgb(static_cast<float>(range.headroom()));
  transform.initRegamma().setPq(static_cast<float>(range.peak));
  setMatrix(transform, *matrix);
  return matrix;
}
} // namespace

std::optional<desktop::display::color::Matrix>
Screen::fillConversion(::ColorTransform::Builder transform, const Conversion &conversion) {
  using namespace desktop::display::color;
  const auto &[color, hdr, kelvin, room] = conversion;
  if (hdr) {
    return ::fillConversion(transform, hdr->display, hdr->range, kelvin);
  }
  if (!room) {
    return ::fillConversion(transform, color, kelvin);
  }
  // The panel composes in its own primaries, so each channel is converted apart, by one table that
  // has a point for each of its values.
  auto gains = kelvin != kNeutralKelvin ? nightGains(color.primaries, kelvin)
                                        : std::array<double, 3>{1, 1, 1};
  auto points = desktop::compositor::panelTable(
      *room, gains,
      color.curve ? std::span<const uint16_t>(*color.curve) : std::span<const uint16_t>());
  auto table = transform.initRegamma().initTable(static_cast<unsigned>(points.size()));
  for (unsigned index = 0; index < table.size(); ++index) {
    table.set(index, points[index]);
  }
  return std::nullopt;
}

desktop::base::Task Screen::convertColor(uint32_t identifier, Conversion conversion, bool announce,
                                         bool withPicture) {
  auto *output = outputFor(identifier);
  if (!output || !output->display) {
    co_return;
  }
  const auto &[color, hdr, kelvin, room] = conversion;
  auto request = output->display->setColorRequest();
  auto matrix = fillConversion(request.initTransform(), conversion);
  request.setWithPicture(withPicture);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    desktop::base::logWarning("Output %u's display engine did not take its conversion (%ld).",
                              identifier, static_cast<long>(answer.status()));
    if (auto *still = outputFor(identifier); still && (still->colorSent == conversion)) {
      still->colorSent.reset();
    }
    co_return;
  }
  if (matrix && announce) {
    auto warm = kelvin != desktop::display::color::kNeutralKelvin;
    const auto &rows = matrix->rows;
    desktop::base::logInfo("Output %u's display engine converts %s%s: "
                           "%.4f %.4f %.4f / %.4f %.4f %.4f / %.4f %.4f %.4f.",
                           identifier,
                           hdr ? "to HDR10"
                           : desktop::display::color::wide(color)
                               ? "its own primaries to its display"
                               : "sRGB to its display",
                           warm ? ", warmed" : "", rows[0][0], rows[0][1], rows[0][2], rows[1][0],
                           rows[1][1], rows[1][2], rows[2][0], rows[2][1], rows[2][2]);
  }
}

bool Screen::takesHeadroom(const Output &output) const {
  return primary(output) && output.builtIn && output.colorTransform && !output.hdr &&
         !output.headroomRefused && (backlight_ == Backlight::kPresent) && (dimmest_ > 0) &&
         onGpu(output) && output.gpu->tenBits() && desktop::display::color::wide(output.color);
}

desktop::compositor::PanelHeadroom::Panel Screen::panelOf(const Output &output) const {
  desktop::compositor::PanelHeadroom::Panel panel;
  if (brightnessPercent_) {
    auto level = desktop::compositor::brightnessLevel(*brightnessPercent_);
    panel.light = dimmest_ + (1 - dimmest_) * level / 0xffff;
  }
  panel.onBattery = onBattery_;
  // Unlike a monitor lit in HDR, a panel looks the same in it, so it is on until turned off.
  panel.allowed =
      takesHeadroom(output) && brightnessPercent_ &&
      (!chosenHdr_ || output.identity.empty() || chosenHdr_(output.identity).on.value_or(true));
  return panel;
}

bool Screen::showsBright(const Output &output) {
  if (!primary(output) || !output.builtIn) {
    return false;
  }
  auto key = keyOf(output);
  return std::ranges::any_of(windows_, [&](Entry &entry) {
    auto bright = false;
    services(entry, [&bright](WindowService &service) { bright |= service.bright(); });
    return bright && (entry.placedOn == key) && visible(entry.service->identifier());
  });
}

void Screen::followHeadroom(Output &output) {
  using desktop::compositor::PanelHeadroom;
  if (output.movingHeadroom) {
    output.headroomDue = true;
    if (output.headroomTimer.valid()) {
      output.headroomTimer.set(desktop::base::Deadline(std::chrono::microseconds(monotonicNow())));
    }
    return;
  }
  if (!output.extended && !output.headroom.extended() &&
      !(output.bright && (PanelHeadroom::offered(panelOf(output)) > 1))) {
    return;
  }
  output.movingHeadroom = true;
  executor_.spawn(moveHeadroom(output));
}

desktop::base::Task Screen::moveHeadroom(Output &output) {
  // How often to look again whether what is queued has reached the screen.
  constexpr uint64_t kSettling = 1000;
  for (;;) {
    output.headroomDue = false;
    auto now = monotonicNow();
    auto was = output.headroom.now();
    auto due = output.headroom.advance(now, panelOf(output), showsBright(output),
                                       output.extended && !output.extendedPass);
    if (output.headroom.now() != was) {
      sendColor(output);
      sendBacklight();
      composeWindows(output);
    }

    if (output.headroom.extended() != output.extended) {
      output.switching = true;
      if (!output.presentsQueued.empty() || output.presenting) {
        due = now + kSettling;
      } else {
        co_await switchRange(output);
        due.reset();
      }
    } else if (std::exchange(output.switching, false)) {
      wake(output);
    }

    if (output.headroomDue) {
      continue;
    }
    if (!due) {
      break;
    }
    if (!output.headroomTimer.valid()) {
      try {
        output.headroomTimer = desktop::base::Timer::create();
      } catch (const std::exception &thrown) {
        desktop::base::logWarning("Could not make the backlight's timer (%s); HDR is shown in "
                                  "ordinary range.",
                                  thrown.what());
        output.headroomRefused = true;
        dropHeadroom(output);
        recolor(output);
        wake(output);
        break;
      }
    }
    output.headroomTimer.set(desktop::base::Deadline(std::chrono::microseconds(*due)));
    (void)co_await desktop::base::Awaitable(executor_, output.headroomTimer.handle());
  }
  output.movingHeadroom = false;
}

desktop::base::Async<bool> Screen::switchRange(Output &output) {
  output.extended = output.headroom.extended();
  auto conversion = conversionOf(output);
  auto request = output.display->setColorRequest();
  (void)fillConversion(request.initTransform(), conversion);
  request.setWithPicture(true);
  auto answer = co_await request.send();
  if (!output.switching) {
    // Dropped meanwhile, and the engine told so since.
    co_return true;
  }

  auto space = compositionSpaceOf(output);
  if (!answer.ok() || (onGpu(output) && !output.gpu->setSpace(space))) {
    desktop::base::logWarning("Output %u cannot change its range (%ld); HDR is shown in ordinary "
                              "range.",
                              output.identifier, static_cast<long>(answer.status()));
    output.headroomRefused = true;
    dropHeadroom(output);
    recolor(output);
    wake(output);
    noticeOutputs();
    co_return true;
  }
  output.colorSent = std::move(conversion);
  output.extendedPass = output.extended ? output.nextPass : 0;
  if (output.extended) {
    desktop::base::logInfo("Output %u makes room for HDR, up to %.3g times ordinary white.",
                           output.identifier,
                           desktop::compositor::PanelHeadroom::offered(panelOf(output)));
  } else {
    desktop::base::logInfo("Output %u is back in ordinary range.", output.identifier);
  }
  output.switching = false;
  composeIn(output, std::move(space));
  // The night light or the display's color may have changed since the engine was told.
  sendColor(output);
  co_return true;
}

bool Screen::dropHeadroom(Output &output) {
  auto risen = output.headroom.now() > 1;
  output.headroom = {};
  output.switching = false;
  output.extendedPass = 0;
  if (!std::exchange(output.extended, false)) {
    return false;
  }
  output.colorSent = conversionOf(output);
  executor_.spawn(convertColor(output.identifier, *output.colorSent, false, true));
  if (risen) {
    sendBacklight();
  }
  return true;
}

void Screen::applyScale(Output &output, uint32_t scale) {
  if (scale == output.scale) {
    return;
  }
  desktop::base::logInfo("Output %u (%s) is at a scale of %u/120.", output.identifier,
                         output.connector.c_str(), scale);
  output.scale = scale;
  output.title = openTitle(titleFamily_, appearance_.caption, scale);
  if (output.active && output.surface) {
    const auto &area = output.scene.output();
    resize(output, area.width, area.height, output.stride);
  }
}

desktop::base::Async<bool> lightOutput(desktop::rpc::Display::Client &engine, uint32_t identifier,
                                       const desktop::compositor::DisplayMode &mode,
                                       std::function<void(::ColorTransform::Builder)> convert = {});

void Screen::redisplay() {
  profiles_.clear();
  hdrRefused_.clear();
  rescaleOutputs();
  for (auto &output : outputs_) {
    output->refused.reset();
    auto display = factsOf(*output);
    if (output->hdr && !output->relighting) {
      output->hdr = hdrFor(display);
    }
    applyColor(*output, colorFor(display));
    composeWindows(*output);
    followHeadroom(*output);
  }
  noticeOutputs();
  executor_.spawn(relight());
}

std::optional<desktop::compositor::DisplayMode>
Screen::wantedMode(const std::string &identity,
                   const std::vector<desktop::compositor::DisplayMode> &modes) const {
  auto chosen = chosenMode_ && !identity.empty() ? chosenMode_(identity) : std::nullopt;
  auto variable = !chosenVariableRefresh_ || identity.empty() || chosenVariableRefresh_(identity);
  auto hdr = chosenHdr_ && !identity.empty() && chosenHdr_(identity).on.value_or(false) &&
             !hdrRefused_.contains(identity);
  return desktop::compositor::lightingFor(modes, chosen, variable, hdr);
}

desktop::base::Task Screen::relight() {
  if (!engine_) {
    co_return;
  }
  // By identifier, since lighting one waits and the outputs can change meanwhile.
  struct Change {
    uint32_t identifier;
    DisplayFacts display;
    desktop::compositor::DisplayMode mode;
  };
  std::vector<Change> changing;
  for (const auto &output : outputs_) {
    auto wanted = wantedMode(output->identity, output->modes);
    if (output->mode.width && wanted && (*wanted != output->mode)) {
      changing.push_back({output->identifier, factsOf(*output), *wanted});
    }
  }
  for (const auto &[identifier, display, mode] : changing) {
    if (!co_await light(identifier, display, mode)) {
      if (auto *output = outputFor(identifier)) {
        output->refused = mode;
      }
    }
  }
}

desktop::base::Async<bool> Screen::light(uint32_t identifier, DisplayFacts display,
                                         desktop::compositor::DisplayMode mode) {
  auto *output = outputFor(identifier);
  if (output && output->relighting) {
    // What is lighting it already is followed by another listing, which decides again.
    co_return true;
  }
  auto was = output ? output->hdr : std::nullopt;
  auto color = colorFor(display);
  for (auto refused = false;; refused = true) {
    auto hdr = mode.hdr ? std::optional(hdrFor(display)) : std::nullopt;
    if (!hdr && !was && !refused) {
      co_return co_await lightOutput(*engine_, identifier, mode);
    }

    // The output composes for how it is about to be lit from here on, and draws nothing until it
    // is. What its framebuffer holds is shown as it lights, so that is black, which is the same in
    // both.
    Conversion conversion{color, hdr, nightKelvin_, std::nullopt};
    if (output) {
      output->relighting = true;
      if (onGpu(*output)) {
        stopGpu(*output, hdr ? "it is being lit in HDR" : "it is being lit without HDR",
                Leaving::kReopening);
      }
      output->hdr = hdr;
      output->colorSent = conversion;
      applyColor(*output, color);
      if (output->pixels) {
        memset(output->pixels, 0, output->extent);
      }
    }
    auto lit = co_await lightOutput(*engine_, identifier, mode,
                                    [&conversion](::ColorTransform::Builder transform) {
                                      (void)fillConversion(transform, conversion);
                                    });
    if (hdr && lit) {
      desktop::base::logInfo("Output %u is lit in HDR: ordinary white at %.0f cd/m², up to %.0f.",
                             identifier, hdr->range.white, hdr->range.peak);
    }
    if (hdr && !lit) {
      desktop::base::logWarning("Output %u could not be lit in HDR; lighting it without.",
                                identifier);
      hdrRefused_.insert(display.identity);
      mode.hdr = false;
      continue;
    }

    output = outputFor(identifier);
    if (output) {
      output->relighting = false;
      if (!lit) {
        // Left as it was, or put out, and then it is lit again when it is next listed.
        output->hdr = was;
        output->colorSent.reset();
      }
      recolor(*output);
      if (output->active && output->surface) {
        const auto &area = output->scene.output();
        resize(*output, area.width, area.height, output->stride);
        composeWindows(*output);
        cursorChanged(true);
      }
      noticeOutputs();
    }
    co_return lit;
  }
}

void Screen::rescaleOutputs() {
  for (auto &output : outputs_) {
    applyScale(*output, scaleFor(*output));
  }
}

bool Screen::restyle(const desktop::ui::Appearance &appearance) {
  auto next = appearance;
  if (next.caption.family != titleFamily_) {
    if (desktop::drawing::installedFonts()->matchFamily(next.caption.family.c_str())->count()) {
      titleFamily_ = next.caption.family;
    } else {
      desktop::base::logError("The caption font %s is not installed; keeping %s.",
                              next.caption.family.c_str(), titleFamily_.c_str());
      next.caption.family = appearance_.caption.family;
      next.caption.bold = appearance_.caption.bold;
    }
  }

  appearance_ = std::move(next);
  // A UI font whose text is taller grows the panel, which takes that from every output's tiled
  // area, so the outputs are arranged again.
  auto panel = panelHeightFor(appearance_);
  auto grew = std::exchange(panelHeight_, panel) != panel;
  if (!valid()) {
    return true;
  }

  retitle();
  if (grew) {
    desktop::base::logInfo("The panel is %u units tall for the UI font.", panelHeight_);
    arrange();
  }
  return true;
}

void Screen::chooseBackend() {
  if (desktop::base::commandLineOption("composition") == "cpu") {
    desktop::base::logInfo("Composing on the CPU, as the boot command line asks.");
    return;
  }

  std::string why;
  gpuDevice_ = desktop::compositor::GpuDevice::open(why);
  if (!gpuDevice_) {
    desktop::base::logInfo("Composing on the CPU: %s.", why.c_str());
    gpuUnopened_ = true;
    return;
  }
  const auto &area = out().scene.output();
  if (!openGpu(out(), area.width, area.height, why)) {
    gpuDevice_.reset();
    desktop::base::logInfo("Composing on the CPU: %s.", why.c_str());
    gpuUnopened_ = true;
    return;
  }
  gpuWanted_ = true;
  desktop::base::logInfo("Composing on the GPU: %s.", gpuDevice_->name().c_str());
  if (desktop::base::commandLineOption("cursor") == "software") {
    desktop::base::logInfo("Drawing the cursor in the compositor, as the boot command line asks.");
  }
}

bool Screen::gpuFailed() const {
  return gpuFailedAtStart_ || std::ranges::any_of(outputs_, [](const auto &output) {
           return output->active && !onGpu(*output) && output->recovery.failing();
         });
}

void Screen::followGpu() {
  if (!tellingGpuFailure_ && (gpuFailed() != gpuFailureTold_)) {
    tellingGpuFailure_ = true;
    executor_.spawn(tellGpuFailure());
  }
}

// The display's driver has a GPU for it whether or not the GPU came up, and one that did not
// refuses every call (drivers/gpu.md). A display without a GPU refuses the accelerator itself, and
// Venus shares no memory with windows, so neither is a failure.
desktop::base::Task Screen::findFailedGpu(desktop::rpc::Display::Client &engine) {
  auto accelerated = co_await engine.acceleratorRequest().send();
  if (!accelerated.ok()) {
    co_return;
  }
  desktop::base::rpc::Client transport(executor_, accelerated.handles.gpu.take(),
                                       desktop::rpc::Gpu::kInterfaceId);
  desktop::rpc::Gpu::Client gpu(transport);
  transport.start();
  auto answer = co_await gpu.capabilitiesRequest().send();
  auto venus = answer.ok() && (answer.results().getProtocol() == ::GpuProtocol::VENUS);
  transport.stop();
  if (!venus) {
    desktop::base::logWarning("The display's GPU failed, so the desktop stays on the CPU.");
    gpuFailedAtStart_ = true;
    followGpu();
  }
}

desktop::base::Task Screen::tellGpuFailure() {
  auto status = desktop::SystemCallError::kSuccess;
  while ((status == desktop::SystemCallError::kSuccess) && (gpuFailed() != gpuFailureTold_)) {
    auto failed = gpuFailed();
    auto opened = co_await desktop::base::openService(executor_, "crashreporter");
    status = opened.status();
    if (!opened.ok()) {
      break;
    }
    desktop::base::rpc::Client transport(executor_, opened.handles.service.take(),
                                         desktop::rpc::CrashReporter::kInterfaceId);
    desktop::rpc::CrashReporter::Client reporter(transport);
    transport.start();
    auto request = reporter.gpuFailedRequest();
    request.setFailed(failed);
    auto answer = co_await request.send();
    transport.stop();
    status = answer.status();
    if (answer.ok()) {
      gpuFailureTold_ = failed;
    }
  }
  if (status != desktop::SystemCallError::kSuccess) {
    desktop::base::logWarning("The crash reporter could not be told of the GPU: %ld.",
                              static_cast<long>(status));
  }
  tellingGpuFailure_ = false;
}

bool Screen::anyOnGpu() const {
  return std::ranges::any_of(outputs_, [](const auto &output) { return onGpu(*output); });
}

Screen::Output *Screen::outputWith(const Scene &scene) {
  for (auto &output : outputs_) {
    if (&output->scene == &scene) {
      return output.get();
    }
  }
  return nullptr;
}

bool Screen::openGpu(Output &output, uint32_t width, uint32_t height, std::string &why) {
  // A device no output presents on any more may be one a GPU reset lost, so another is opened,
  // unless the last output on it left only to open another swapchain there. The old one lasts as
  // long as the buffers made through it, which are mirrored until replaced.
  auto reopening = std::exchange(gpuReopening_, false);
  if (!gpuDevice_ || (!anyOnGpu() && !reopening)) {
    auto device = desktop::compositor::GpuDevice::open(why);
    if (!device) {
      return false;
    }
    gpuDevice_ = std::move(device);
  }
  auto backend =
      std::shared_ptr<desktop::compositor::GpuBackend>(desktop::compositor::GpuBackend::open(
          gpuDevice_, output.identifier, output.connector, width, height, why, output.composing,
          output.hdr || desktop::display::color::wide(output.color)));
  if (!backend) {
    return false;
  }
  backend->setCameraRows(output.camera.height);
  if (!backend->start(executor_)) {
    why = "no thread could wait for presents";
    backend->close();
    return false;
  }
  output.gpu = std::move(backend);
  output.onScreen.reset();
  output.scanning = 0;
  executor_.spawn(watchPresents(output));
  if (!std::exchange(gpuPressureWatched_, true)) {
    executor_.spawn(trimGpuUnderPressure());
  }

  // A window committed at another scale uses hardware linear texture filtering on the GPU.
  // The CPU path keeps the nearest pixel rather than filtering it in software.
  output.scene.setSmoothResampling(true);
  output.scene.setEffects(true);
  startCursorPlane(output);
  return true;
}

void Screen::startCursorPlane(Output &output) {
  if (desktop::base::commandLineOption("cursor") == "software") {
    return;
  }
  output.cursorPlane.start();
  output.cursorPlane.moved(output.scene.cursorX(), output.scene.cursorY(),
                           output.scene.cursorShown());
  if (!output.cursorSending) {
    output.cursorSending = true;
    executor_.spawn(sendCursor(output));
  }
}

std::optional<desktop::compositor::WindowMemory> Screen::make(uint32_t width, uint32_t height,
                                                              bool translucent, std::string &why) {
  if (anyOnGpu()) {
    if (auto memory = gpuDevice_->make(width, height, translucent, why)) {
      return memory;
    }

    // A raster image drawn on the GPU would be uploaded once and never again, so a window without a
    // shared buffer cannot be drawn there. Every window moves to the CPU instead.
    fallBackAll("a " + std::to_string(width) + "x" + std::to_string(height) +
                " window buffer could not be shared: " + why);
    wake();
  }
  return rasterBuffers_.make(width, height, translucent, why);
}

std::optional<desktop::compositor::WindowMemory>
Screen::makeSamples(uint32_t width, uint32_t height, const desktop::compositor::Samples &samples,
                    std::string &why) {
  if (anyOnGpu()) {
    if (auto memory = gpuDevice_->makeSamples(width, height, samples, why)) {
      return memory;
    }

    // As for a buffer of pixels, every window moves to the CPU rather than show this one by
    // uploading it at each commit.
    fallBackAll("a " + std::to_string(width) + "x" + std::to_string(height) +
                " buffer of video samples could not be shared: " + why);
    wake();
  }
  return rasterBuffers_.makeSamples(width, height, samples, why);
}

desktop::compositor::Drawn Screen::drawn(const desktop::compositor::WindowMemory &memory,
                                         const Scene &scene) {
  // An output composing on the CPU draws a buffer's pages, or for one of video samples, the pixels
  // made of them, and a buffer drawn on the GPU, which has neither, shows nothing there.
  auto *output = outputWith(scene);
  if (!output || !onGpu(*output)) {
    memory.mirror.reset();
    return {desktop::compositor::pixelsOf(memory), memory.keep};
  }
  auto &gpu = *output->gpu;
  if (memory.texture && (memory.maker == gpu.maker())) {
    return {memory.texture, memory.keep};
  }

  // Drawn on the GPU by the client and attached through a device before this one, as when the
  // compositor fell back to the CPU and opened another device to compose on the GPU again: imported
  // into this one as well, the first time it draws it, since a client presenting through a
  // swapchain goes on committing the buffers it attached and never attaches them again. One this
  // device cannot import shows nothing, and is not tried again on it.
  if (memory.source) {
    if (memory.reimportTried.lock().get() != gpu.maker()) {
      memory.reimportTried = gpu.device().shared_from_this();
      memory.reimported.reset();
      std::string why;
      auto error = desktop::SystemCallError::kSuccess;
      if (auto again = gpu.device().reimport(*memory.source, why, error)) {
        memory.reimported = std::make_shared<desktop::compositor::WindowMemory>(std::move(*again));
      } else {
        desktop::base::logWarning("A window's GPU buffer could not be imported again: %s.",
                                  why.c_str());
      }
    }
    if (!memory.reimported) {
      return {};
    }
    return {memory.reimported->texture, memory.reimported};
  }

  // Drawn on a GPU before this one, with no pages the CPU could copy: nothing is shown until its
  // client commits another buffer.
  auto pixels = desktop::compositor::pixelsOf(memory);
  if (!pixels) {
    return {};
  }

  // Pages this GPU cannot sample, made on the CPU or by a device before this one, are copied into
  // a buffer it made, since a raster image drawn on the GPU is uploaded once and never again; for
  // video samples, the pixels made of them are.
  auto &mirror = memory.mirror;
  if (!mirror || (mirror->memory.maker != gpu.maker())) {
    auto width = static_cast<uint32_t>(pixels->width());
    auto height = static_cast<uint32_t>(pixels->height());
    std::string why;
    auto made = gpu.device().make(width, height, memory.translucent, why);
    if (!made) {
      fallBackAll("a " + std::to_string(width) + "x" + std::to_string(height) +
                  " window buffer could not be mirrored: " + why);
      return {pixels, memory.keep};
    }
    mirror = std::make_shared<desktop::compositor::Mirror>();
    mirror->sourceKeep = memory.keep;
    mirror->memory = std::move(*made);
    mirror->stale = false;
  }
  // The pixels of samples are made afresh at each commit, into the same memory.
  mirror->source = std::move(pixels);
  if (!mirror->stale) {
    mirror->stale = true;
    output->mirrors.push_back(mirror);
  }
  return {mirror->memory.texture, mirror};
}

void Screen::refreshMirrors(Output &output) {
  for (const auto &weak : output.mirrors) {
    auto mirror = weak.lock();
    if (!mirror || !mirror->stale) {
      continue;
    }
    mirror->stale = false;
    SkPixmap from;
    SkPixmap to;
    if (!mirror->source->peekPixels(&from) || !mirror->memory.raster->peekPixels(&to)) {
      continue;
    }
    auto row = static_cast<size_t>(std::min(from.width(), to.width())) * sizeof(uint32_t);
    for (int y = 0; y < std::min(from.height(), to.height()); ++y) {
      memcpy(to.writable_addr(0, y), from.addr(0, y), row);
    }
  }
  output.mirrors.clear();
}

// Only while some output composes on the GPU: a buffer drawn there has no pages the CPU could read,
// so an output composing on the CPU shows nothing of it.
std::optional<desktop::compositor::WindowMemory>
Screen::attach(desktop::base::Channel resource, desktop::base::Channel chroma,
               const desktop::compositor::GpuLayout &layout, std::string &why,
               desktop::SystemCallError &error) {
  if (!anyOnGpu()) {
    why = "the compositor composes on the CPU";
    error = desktop::SystemCallError::kNoCall;
    return std::nullopt;
  }
  std::vector<SkISize> showable;
  for (const auto &output : outputs_) {
    if (onGpu(*output)) {
      showable.push_back(
          SkISize::Make(static_cast<int>(output->gpu->width()),
                        static_cast<int>(output->gpu->height() - output->camera.height)));
    }
  }
  return gpuDevice_->attach(std::move(resource), std::move(chroma), layout, showable, why, error);
}

void Screen::stopGpu(Output &output, const std::string &why, Leaving leaving) {
  gpuReopening_ = leaving == Leaving::kReopening;
  // A failure is tried again later, since a GPU reset that lost the compositor's work leaves a GPU
  // that works.
  auto left = monotonicNow();
  if (leaving != Leaving::kFailed) {
    desktop::base::logInfo("Output %u stops composing on the GPU: %s.", output.identifier,
                           why.c_str());
  } else if (output.recovery.fellBack(left)) {
    desktop::base::logWarning(
        "Output %u composes on the CPU: %s; trying the GPU again in %llu s.", output.identifier,
        why.c_str(), static_cast<unsigned long long>((*output.recovery.due() - left) / 1000000));
    if (!output.returning) {
      output.returning = true;
      executor_.spawn(returnToGpu(output));
    }
  } else {
    desktop::base::logWarning("Output %u composes on the CPU from now on: %s.", output.identifier,
                              why.c_str());
  }
  stopCursorPlane(output);
  output.gpu->close();
  if (dropHeadroom(output)) {
    output.composing = compositionSpaceOf(output);
    composeWindows(output);
  }
  output.mirrors.clear();
  output.scene.setEffects(false);
  output.scene.setSmoothResampling(false);
  auto key = keyOf(output);
  for (auto &entry : windows_) {
    if (entry.placedOn == key) {
      services(entry, [](WindowService &service) { service.reshow(); });
    }
  }

  // The GPU is idle once the backend closes, so nothing it queued samples a buffer any more, and
  // what those presents carried is answered, shown or not.
  auto now = monotonicNow();
  for (auto &queued : output.presentsQueued) {
    if (queued.record) {
      queued.record->present = static_cast<uint32_t>(now - queued.composited);
      record(output, *queued.record);
    }
  }
  output.presentsQueued.clear();
  output.awaitingImage = false;
  output.pacing.clear();
  output.snapshotPass = 0;
  answer(output, UINT64_MAX, 0);
  if (output.blankWhenShown) {
    output.blankWhenShown = false;
    executor_.spawn(setBlank());
  }
  followGpu();
}

void Screen::fallBack(Output &output, const std::string &why) {
  stopGpu(output, why);

  // Attached again, so the frame's caches are made for the CPU canvas and everything is damaged.
  // The CPU path's first flush shows the output's own surface again.
  const auto &area = output.scene.output();
  resize(output, area.width, area.height, output.stride);
}

void Screen::fallBackAll(const std::string &why) {
  for (auto &output : outputs_) {
    if (onGpu(*output)) {
      fallBack(*output, why);
    }
  }
}

desktop::base::Task Screen::returnToGpu(Output &output) {
  desktop::base::Timer timer;
  try {
    timer = desktop::base::Timer::create();
  } catch (const std::exception &thrown) {
    desktop::base::logWarning("Could not make the timer to try the GPU again (%s); output %u "
                              "composes on the CPU from now on.",
                              thrown.what(), output.identifier);
    output.returning = false;
    co_return;
  }

  while (auto due = output.recovery.due()) {
    timer.set(desktop::base::Deadline(std::chrono::microseconds(*due)));
    (void)co_await desktop::base::Awaitable(executor_, timer.handle());
    if (onGpu(output)) {
      break;
    }
    // Another fallback meanwhile moved the attempt.
    if (output.recovery.due() != due) {
      continue;
    }

    // Not while the output is dark or being lit another way, which a present fails on, or not
    // composed onto.
    auto now = monotonicNow();
    if (output.dark || !output.active || !output.surface || output.relighting) {
      output.recovery.postpone(now);
      continue;
    }

    std::string why;
    const auto &area = output.scene.output();
    if (openGpu(output, area.width, area.height, why)) {
      output.recovery.returned(now);
      desktop::base::logWarning("Output %u composes on the GPU again: %s.", output.identifier,
                                gpuDevice_->name().c_str());

      // Its windows shown again with what this GPU samples, and the scene attached again for its
      // canvas, which damages everything.
      auto key = keyOf(output);
      for (auto &entry : windows_) {
        if (entry.placedOn == key) {
          services(entry, [](WindowService &service) { service.reshow(); });
        }
      }
      resize(output, area.width, area.height, output.stride);
      wake(output);
      break;
    }
    if (output.recovery.failed(now)) {
      desktop::base::logInfo(
          "Could not compose output %u on the GPU again (%s); trying again in %llu s.",
          output.identifier, why.c_str(),
          static_cast<unsigned long long>((*output.recovery.due() - now) / 1000000));
    } else {
      desktop::base::logWarning(
          "Could not compose output %u on the GPU again (%s); it composes on the CPU from now on.",
          output.identifier, why.c_str());
    }
    followGpu();
  }
  followGpu();
  output.returning = false;
}

bool Screen::joinsGpu(const Output &output) const {
  return gpuWanted_ && !onGpu(output) && !output.returning && !output.recovery.abandoned() &&
         !output.dark && !held(output);
}

bool Screen::rejoinGpu(Output &output) {
  if (!output.active || !output.surface || !joinsGpu(output)) {
    return false;
  }
  const auto &area = output.scene.output();
  return resize(output, area.width, area.height, output.stride);
}

void Screen::wake() {
  // A title changing draws its frame again, which wakes this.
  noticeCurrent();
  for (auto &output : outputs_) {
    if (output->active) {
      wake(*output);
    }
  }
}

void Screen::wake(Output &output) {
  // Set here rather than inside the pass, since a Task is queued and does not start before this
  // returns; otherwise two calls before it started would run two passes. An output being lit in HDR
  // or out of it, or about to compose with room for it or without, draws nothing until it is, and
  // is woken then (light, moveHeadroom).
  if (auto bright = showsBright(output); bright != output.bright) {
    output.bright = bright;
    followHeadroom(output);
  }
  if (output.presenting || output.display == nullptr || held(output)) {
    return;
  }

  // Drawing on the GPU waits for the queued present to be shown, which wakes this again, and then
  // for the Pacing. A pass that draws nothing answers its commits, and one while the display is
  // dark draws nothing, so neither waits.
  if (onGpu(output) && !output.dark && (output.scene.dirty() || output.scene.animating())) {
    if (output.paced || !output.presentsQueued.empty()) {
      return;
    }
    auto now = monotonicNow();
    output.plan = output.pacing.plan(now);
    if (output.plan.start > now) {
      if (!output.paceTimer.valid()) {
        try {
          output.paceTimer = desktop::base::Timer::create();
        } catch (const std::exception &thrown) {
          desktop::base::logWarning("Could not make the pacing timer (%s); passes start at once.",
                                    thrown.what());
        }
      }
      if (output.paceTimer.valid()) {
        output.paced = true;
        executor_.spawn(paceTo(output, output.plan.start));
        return;
      }
    }
  }

  output.presenting = true;
  executor_.spawn(present(output));
}

desktop::base::Task Screen::paceTo(Output &output, uint64_t start) {
  output.paceTimer.set(desktop::base::Deadline(std::chrono::microseconds(start)));
  auto status = co_await desktop::base::Awaitable(executor_, output.paceTimer.handle());
  output.paced = false;
  if (status != desktop::SystemCallError::kSuccess) {
    desktop::base::logWarning("Waiting to start a pass failed with %ld.",
                              static_cast<long>(status));
  }

  // Not wake(), which at or after `start` would place the pass a refresh later.
  if (!output.presenting && output.display != nullptr && !held(output)) {
    output.presenting = true;
    executor_.spawn(present(output));
  }
}

Screen::GpuMemory Screen::gpuMemory() const {
  GpuMemory memory;
  if (!gpuDevice_ || !anyOnGpu()) {
    return memory;
  }
  memory.device = gpuDevice_->memory();
  for (const auto &output : outputs_) {
    if (onGpu(*output)) {
      memory.outputs.emplace_back(output->identifier, output->gpu->memory());
    }
  }
  return memory;
}

void Screen::gpuWorked() {
  auto now = monotonicNow();
  gpuWorkedAt_ = now;
  if (now - gpuTrimmedAt_ >= kGpuIdle) {
    gpuTrimmedAt_ = now;
    trimGpu(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::microseconds(kGpuUnused)));
  }
  if (!std::exchange(gpuIdleTrimming_, true)) {
    executor_.spawn(trimGpuWhenIdle());
  }
}

void Screen::trimGpu(std::chrono::milliseconds unused) {
  // The device first: its context's cleanup lets go of what finished GPU work held, which the
  // outputs' recorders keep.
  if (gpuDevice_) {
    gpuDevice_->trim(unused);
  }
  for (auto &output : outputs_) {
    if (onGpu(*output)) {
      output->gpu->trim(unused);
    }
  }
}

void Screen::freeUnusedGpu() {
  if (gpuDevice_) {
    gpuDevice_->freeUnused();
  }
  for (auto &output : outputs_) {
    if (onGpu(*output)) {
      output->gpu->freeUnused();
    }
  }
}

uint64_t Screen::gpuKept() const {
  uint64_t kept = 0;
  if (gpuDevice_) {
    auto memory = gpuDevice_->memory();
    kept += memory.context.kept + memory.wrapping.kept;
  }
  for (const auto &output : outputs_) {
    if (onGpu(*output)) {
      kept += output->gpu->memory().recorder.kept;
    }
  }
  return kept;
}

desktop::base::Task Screen::trimGpuWhenIdle() {
  if (!gpuIdleTimer_.valid()) {
    try {
      gpuIdleTimer_ = desktop::base::Timer::create();
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("GPU memory nothing uses is kept while idle: %s.", thrown.what());
      co_return;
    }
  }

  // The last pass the first idle trim followed, zero before it.
  uint64_t trimmedAfter = 0;
  auto due = gpuWorkedAt_ + kGpuIdle;
  for (;;) {
    gpuIdleTimer_.set(desktop::base::Deadline(std::chrono::microseconds(due)));
    if (co_await desktop::base::Awaitable(executor_, gpuIdleTimer_.handle()) !=
        desktop::SystemCallError::kSuccess) {
      break;
    }
    auto now = monotonicNow();
    if (now < gpuWorkedAt_ + kGpuIdle) {
      trimmedAfter = 0;
      due = gpuWorkedAt_ + kGpuIdle;
      continue;
    }
    trimGpu(std::chrono::milliseconds(0));
    if (trimmedAfter == gpuWorkedAt_) {
      break;
    }
    trimmedAfter = gpuWorkedAt_;
    due = now + kGpuIdle;
  }
  gpuIdleTrimming_ = false;
}

desktop::base::Task Screen::trimGpuUnderPressure() {
  desktop::PressureHandle pressure;
  if (desktop::base::systemPressureObject(&pressure) != desktop::SystemCallError::kSuccess) {
    desktop::base::logWarning("The memory pressure object could not be had, so GPU memory nothing "
                              "uses is kept however short memory is.");
    co_return;
  }
  desktop::base::OwnedHandle held(pressure);

  // Each level entered frees once: warning what nothing uses, critical the atlases and uploads
  // too. The level stays set while it lasts, so each wait is for another level.
  auto wanted = desktop::kSignalPressureWarning | desktop::kSignalPressureCritical;
  for (;;) {
    desktop::base::Awaitable change(executor_, pressure, wanted);
    if (co_await change != desktop::SystemCallError::kSuccess) {
      co_return;
    }
    auto level = change.observed();
    if (level & desktop::kSignalPressureNormal) {
      wanted = desktop::kSignalPressureWarning | desktop::kSignalPressureCritical;
      continue;
    }
    auto critical = (level & desktop::kSignalPressureCritical) != 0;
    wanted = desktop::kSignalPressureNormal | (critical ? 0 : desktop::kSignalPressureCritical);
    if (!anyOnGpu()) {
      continue;
    }
    auto before = gpuKept();
    if (critical) {
      freeUnusedGpu();
    } else {
      trimGpu(std::chrono::milliseconds(0));
    }
    auto after = gpuKept();
    desktop::base::logInfo(
        "Memory is %s: freed %llu KB of GPU memory nothing used.",
        critical ? "critically short" : "short",
        static_cast<unsigned long long>((before - std::min(before, after)) / 1024));
  }
}

std::optional<std::vector<Screen::Pass>> Screen::passesSince(uint32_t identifier, uint64_t since) {
  auto *output = (identifier == kPrimaryOutput) ? &outputAt(primaryKey()) : outputFor(identifier);
  if (!output) {
    return std::nullopt;
  }
  std::vector<Pass> found;
  for (const auto &pass : output->passes) {
    if (pass.sequence > since) {
      found.push_back(pass);
    }
  }
  return found;
}

void Screen::redraw(desktop::rpc::Compositor::RedrawContext context) {
  // With no display no pass runs, and there is nothing to draw. The primary output is the one
  // drawn, which the first stops being while dark.
  auto &primary = outputAt(primaryKey());
  if (primary.display == nullptr) {
    context.reply();
    return;
  }

  const auto &output = primary.scene.output();
  primary.scene.damage(Rectangle{0, 0, output.width, output.height});
  primary.redrawing.push_back({std::move(context), 0});
  wake();
}

void Screen::forget(const desktop::base::rpc::Server &caller) {
  for (auto &output : outputs_) {
    std::erase_if(output->redrawing, [&caller](const Redraw &redraw) {
      return redraw.context.replyTarget().server == &caller;
    });
  }
  std::erase_if(brightnessWaits_, [&caller](const BrightnessWait &wait) {
    return wait.context.replyTarget().server == &caller;
  });
  std::erase_if(lockedWaits_, [&caller](const LockedWait &wait) {
    return wait.context.replyTarget().server == &caller;
  });
  withdraw(caller);
  if (barItemWait_ && barItemWait_->replyTarget().server == &caller) {
    barItemWait_.reset();
  }
  std::erase_if(playingWaits_, [&caller](const PlayingWait &wait) {
    return wait.context.replyTarget().server == &caller;
  });
  players_.gone(&caller);
  playersChanged();
  mediaKeys_.erase(&caller);
  std::erase_if(displayHoldersWaits_, [&caller](const DisplayHoldersWait &wait) {
    return wait.context.replyTarget().server == &caller;
  });
  // The Power service ending lets go of the display; another names its holders again.
  if (displayHoldersFrom_ == &caller) {
    displayHoldersFrom_ = nullptr;
    displayHolders_.clear();
    followDisplayHolders();
  }
  std::erase_if(workspacesWaits_, [&caller](const WorkspacesWait &wait) {
    return wait.context.replyTarget().server == &caller;
  });
  std::erase_if(outputsWaits_, [&caller](const OutputsWait &wait) {
    return wait.context.replyTarget().server == &caller;
  });
  std::erase_if(currentWaits_, [&caller](const CurrentWait &wait) {
    return wait.context.replyTarget().server == &caller;
  });
  std::erase_if(windowsWaits_, [&caller](const WindowsWait &wait) {
    return wait.context.replyTarget().server == &caller;
  });
  std::erase_if(statusesWaits_, [&caller](const StatusesWait &wait) {
    return wait.context.replyTarget().server == &caller;
  });
  std::erase_if(asleepWaits_, [&caller](const AsleepWait &wait) {
    return wait.context.replyTarget().server == &caller;
  });
  std::erase_if(clipboardHistoryWaits_, [&caller](const ClipboardHistoryWait &wait) {
    return wait.context.replyTarget().server == &caller;
  });
  endAutomation(caller);
  if (selecting_ && selecting_->context.replyTarget().server == &caller) {
    (void)stopSelecting();
  }
}

// This thread in the interactive latency class for as long as it lives, and back in the normal
// class after: what a processor runs fastest for (kernel/performance.md#interactive-threads). Only
// drawing a pass has a refresh to meet; the rest of what this thread does, such as routing a
// touchpad's reports, is brief and runs as any thread does, so a pointer resting on a touchpad does
// not hold a processor at its fastest. It must not outlive an await, which would lend the class to
// whatever runs on the thread meanwhile.
class Drawing {
public:
  Drawing() { (void)desktop::base::threadSetLatency(desktop::ThreadLatency::kInteractive); }
  ~Drawing() { (void)desktop::base::threadSetLatency(desktop::ThreadLatency::kNormal); }
  Drawing(const Drawing &) = delete;
  Drawing &operator=(const Drawing &) = delete;
};

desktop::base::Task Screen::present(Output &output) {
  // Said here, since a pass is when commits are answered, and a client left waiting for one is
  // otherwise silent.
  noteStaleCommits();

  // Repeat for anything committed while a flush was in flight, until a pass finds nothing marked.
  // Not at all where lighting the output another way began after this was woken (light).
  for (auto again = !held(output); again;) {
    again = false;

    // Composited and collected before anything is awaited: these commits' damage is in the
    // rectangles about to be presented, and a commit arriving during a round trip belongs to the
    // next pass.
    auto began = monotonicNow();
    auto due = std::exchange(output.due, 0);
    due = due ? due : began;
    std::vector<Rectangle> rectangles;
    std::optional<Drawing> drawing;
    auto gpu = onGpu(output);
    if (gpu && !output.dark) {
      output.scene.advance(began);
    }

    // A buffer that alone makes up the screen, a fullscreen window's, is shown as it is, composing
    // nothing. Another of the window's buffers is shown even when its commit damaged nothing, since
    // the display goes on reading the buffer it replaces, which the commit's answer gives back.
    uint32_t scanned = 0;
    std::shared_ptr<desktop::compositor::Scanout> direct;
    if (gpu && !output.dark) {
      direct = scanout(output, scanned);
      if (direct && !output.scene.dirty() && (output.onScreen.lock() == direct)) {
        direct.reset();
      }
    }
    if (direct) {
      output.scene.takeDamage();
    } else if (gpu && !output.dark && output.scene.dirty()) {
      // Drawn only with something to draw and an image to draw it on, since every image acquired
      // must be presented, and never while the display is dark. With every image shown or queued,
      // the damage waits for a present to reach the screen, which wakes a pass.
      auto busy = false;
      drawing.emplace();
      refreshMirrors(output);
      if (auto *canvas = output.gpu->begin(output.scene, busy)) {
        rectangles = output.scene.composite(*canvas);
      } else if (busy) {
        output.awaitingImage = true;
      } else {
        fallBack(output, "no swapchain image could be acquired");
        gpu = false;
      }
    }
    // No surface means no mode has been set yet, and the damage waits for one.
    if (!gpu && output.surface) {
      if (output.scene.dirty() && !drawing) {
        drawing.emplace();
      }
      rectangles = output.scene.composite(*output.surface->getCanvas());
    }
    auto composited = monotonicNow();
    Pass pass{.sequence = output.nextPass++,
              .began = began,
              .composite = static_cast<uint32_t>(composited - began),
              .rectangles = static_cast<uint32_t>(rectangles.size())};
    for (const auto &rectangle : rectangles) {
      pass.pixels += uint64_t{rectangle.width} * rectangle.height;
    }
    pass.scannedOut = direct != nullptr;
    // Only a pass on the GPU is aimed at a refresh (Pacing).
    pass.margin = gpu ? static_cast<uint32_t>(output.pacing.margin()) : 0;
    auto drew = !rectangles.empty() || direct;

    // The trusted window takes input only once it has been on the screen a while, counted from the
    // pass that first drew it.
    auto key = keyOf(output);
    for (auto window : {trusted_, lockWindow_}) {
      if (auto *entry = entryFor(window);
          entry && entry->placedOn == key && drew && entry->service->drawn() && visible(window)) {
        entry->trustedInput.shown(composited);
      }
    }

    // A pass carries the commits whose damage it took, of the windows in its scene. One on the GPU
    // that left damage for later took none of it, unless the display is dark: the damage then
    // waits for the display to light, which draws it, but the commits are answered meanwhile, as a
    // hidden window's are (carries). A client may wait for its answer before it draws again, as a
    // Vulkan swapchain waits for an image without end, so one drawing in the dark would otherwise
    // wait until the screen lit.
    if (!gpu || drew || !output.scene.dirty() || output.dark) {
      for (auto &entry : windows_) {
        if (entry.placedOn == key && carries(entry, output, composited)) {
          services(entry, [&](WindowService &service) { service.carry(key, pass.sequence); });
        }
      }
      for (auto &redraw : output.redrawing) {
        if (!redraw.carried) {
          redraw.carried = pass.sequence;
        }
      }
    }

    if (gpu) {
      // A pass starts drawing only once every earlier present is on the screen, so every earlier
      // pass has been drawn, and a buffer this pass's commits replaced is read by nothing: unless
      // the display is showing one of a window's buffers as it is, which it goes on reading until
      // this pass reaches the screen, or a workspace snapshot submitted since may still be copying
      // it. Its commits are then answered once it is queued, so the client has the buffer back a
      // refresh sooner, and otherwise once it is on the screen. A pass that presents nothing is
      // answered with the newest present, which may still sample a buffer its commits replaced, or
      // now if there is none. A failed present leaves nothing on the screen, and the CPU path draws
      // everything again.
      auto early = output.presentsQueued.empty() && !output.onScreen.lock() && !output.snapshotPass;
      auto refresh = std::exchange(output.plan, {}).refresh;
      if (direct) {
        output.presentsQueued.push_back(
            {output.gpu->scan(direct), pass.sequence, composited, pass, refresh, 0, due});
        output.onScreen = direct;
        if (output.scanning != scanned) {
          output.scanning = scanned;
          const auto *entry = entryFor(scanned);
          const char *program =
              entry && !entry->application.empty() ? entry->application.c_str() : "a program";
          if (std::exchange(output.scanLogged, scanned) != scanned) {
            desktop::base::logInfo("Showing %s's fullscreen window on the display as it is.",
                                   program);
          } else {
            desktop::base::logDebug("Showing %s's fullscreen window as it is again.", program);
          }
        }
      } else if (drew) {
        if (auto id = output.gpu->finish()) {
          output.presentsQueued.push_back(
              {id, pass.sequence, composited, pass, refresh, monotonicNow() - began, due});
          gpuWorked();
          output.onScreen.reset();
          if (std::exchange(output.scanning, 0)) {
            desktop::base::logDebug("Composing the screen again.");
          }
        } else {
          early = false;
          fallBack(output, "presenting failed");
        }
      } else if (!output.presentsQueued.empty()) {
        output.presentsQueued.push_back(
            {output.presentsQueued.back().present, pass.sequence, 0, {}});
      } else {
        answer(output, pass.sequence, output.dark ? 0 : monotonicNow());
      }
      if (early && (direct || drew)) {
        composed(output, pass.sequence);
      }

      // Nothing was awaited, so nothing arrived meanwhile, and what arrives next waits for this
      // present to be shown. The drawing ends here, with what the GPU was given.
      continue;
    }

    // The driver's flush is its own work, and the round trip an await.
    drawing.reset();

    // A blank display shows nothing flushed, and unblanking shows the whole framebuffer, so the
    // round trips are skipped. The pixels are composited either way.
    if (idle_.blank()) {
      rectangles.clear();
    }

    // One round trip for the pass, so the driver shows its rectangles together.
    if (!rectangles.empty()) {
      auto request = output.display->flushRequest();
      auto list = request.initRectangles(static_cast<unsigned>(rectangles.size()));
      for (size_t index = 0; index < rectangles.size(); ++index) {
        list[index].setX(rectangles[index].x);
        list[index].setY(rectangles[index].y);
        list[index].setWidth(rectangles[index].width);
        list[index].setHeight(rectangles[index].height);
      }

      auto shown = co_await request.send();
      if (!shown.ok()) {
        // Marked again rather than dropped, so a later pass presents what this one could not. The
        // composited pixels are in the framebuffer either way. A failure does not say which
        // rectangles reached the screen, so all of them are presented again.
        desktop::base::logWarning("Presenting %zu rectangles failed with %ld.", rectangles.size(),
                                  static_cast<long>(shown.status()));
        for (const auto &rectangle : rectangles) {
          output.scene.damage(rectangle);
        }
      }
    }

    // Only passes that drew something, so an idle compositor's record is not displaced. The flush's
    // answer is as near the display as this path sees, short of the scanout reading the pixels.
    auto flushed = monotonicNow();
    if (pass.rectangles) {
      pass.present = static_cast<uint32_t>(flushed - composited);
      record(output, pass);
    }
    answer(output, pass.sequence, idle_.blank() ? 0 : flushed);

    again = drew && !held(output);
  }

  reap();
  output.presenting = false;

  // Reaping reveals what a departed window was covering. On the GPU while the display is dark or
  // every image is in use, the damage waits for the unblank or a present instead, or this would
  // start pass after pass.
  if ((output.scene.dirty() || output.scene.animating()) &&
      !(onGpu(output) && (output.dark || output.awaitingImage))) {
    wake(output);
  }
}

bool Screen::carries(Entry &entry, const Output &output, uint64_t now) {
  auto identifier = entry.service->identifier();
  auto waiting = false;
  services(entry, [&waiting](WindowService &service) { waiting |= service.waiting(); });
  if ((visible(identifier) && !output.dark) || !waiting) {
    return true;
  }

  if (now >= entry.hiddenDue) {
    entry.hiddenDue = now + kHiddenInterval;
    return true;
  }

  // Without a timer to answer it later, it is answered now.
  if (!hiddenTimer_.valid()) {
    try {
      hiddenTimer_ = desktop::base::Timer::create();
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("Could not make the hidden window timer (%s); hidden windows are "
                                "answered at once.",
                                thrown.what());
      return true;
    }
  }

  // One wakeup serves every hidden tab: a pass it starts carries what is due and arms the next.
  // A tab due before the armed wakeup waits for it, so an answer is at most an interval late.
  if (!hiddenArmed_) {
    hiddenArmed_ = true;
    executor_.spawn(wakeHidden(entry.hiddenDue));
  }
  return false;
}

void Screen::noteStaleCommits() {
  auto now = desktop::base::MonotonicClock::now();
  for (auto &entry : windows_) {
    const auto &output = outputAt(entry.placedOn);
    services(entry, [&](WindowService &service) {
      auto stale = service.takeStale(now, kStaleCommit);
      if (!stale) {
        return;
      }
      std::string state = (stale->fenced && stale->timed) ? "held for its ready fence and its time"
                          : stale->fenced                 ? "held for its ready fence"
                          : stale->timed                  ? "held for its time"
                          : stale->carried ? "carried by pass " + std::to_string(stale->carried) +
                                                 ", which has not been answered"
                                           : "not carried by a pass";
      if (stale->abandoned) {
        state += ", its channel closed";
      }
      desktop::base::logWarning(
          "A commit to %s's window %u has waited %lld ms for its answer: %s. The window is %s on "
          "output %u, which is %s and composes on the %s.",
          entry.application.empty() ? "a program" : entry.application.c_str(), service.identifier(),
          static_cast<long long>(stale->waited.count()), state.c_str(),
          visible(entry.service->identifier()) ? "shown" : "hidden", output.identifier,
          output.dark ? "dark" : "lit", onGpu(output) ? "GPU" : "CPU");
    });
  }
}

uint64_t Screen::refreshOf(uint32_t identifier) {
  auto *entry = entryFor(identifier);
  return entry ? outputAt(entry->placedOn).pacing.refresh() : 0;
}

void Screen::releaseTimed(uint64_t due) {
  auto now = monotonicNow();
  uint64_t next = 0;
  for (auto &entry : windows_) {
    auto &output = outputAt(entry.placedOn);
    services(entry, [&](WindowService &service) {
      auto wanted = service.due();
      if (!wanted) {
        return;
      }
      auto at = output.pacing.release(wanted->target, wanted->nearest, now);
      if (at <= now) {
        output.due = due;
        service.release();
      } else {
        next = next ? std::min(next, at) : at;
      }
    });
  }
  if (!next || (timedArmed_ && (timedDue_ == next))) {
    return;
  }

  // Without a timer, each is shown at once.
  if (!timedTimer_.valid()) {
    try {
      timedTimer_ = desktop::base::Timer::create();
    } catch (const std::exception &thrown) {
      desktop::base::logWarning(
          "Could not make the timer for commits asking for a time (%s); they are shown at once.",
          thrown.what());
      for (auto &entry : windows_) {
        services(entry, [](WindowService &service) {
          if (service.due()) {
            service.release();
          }
        });
      }
      return;
    }
  }

  // Arming the timer again moves the wakeup already waiting for it.
  timedDue_ = next;
  timedTimer_.set(desktop::base::Deadline(std::chrono::microseconds(next)));
  if (!timedArmed_) {
    timedArmed_ = true;
    executor_.spawn(wakeTimed());
  }
}

desktop::base::Task Screen::wakeTimed() {
  auto status = co_await desktop::base::Awaitable(executor_, timedTimer_.handle());
  timedArmed_ = false;
  if (status != desktop::SystemCallError::kSuccess) {
    desktop::base::logWarning("Waiting to show a commit at its time failed with %ld.",
                              static_cast<long>(status));
  }
  releaseTimed(timedDue_);
}

desktop::base::Task Screen::wakeHidden(uint64_t due) {
  hiddenTimer_.set(desktop::base::Deadline(std::chrono::microseconds(due)),
                   std::chrono::microseconds(kHiddenSlack));
  auto status = co_await desktop::base::Awaitable(executor_, hiddenTimer_.handle());
  hiddenArmed_ = false;
  if (status != desktop::SystemCallError::kSuccess) {
    desktop::base::logWarning("Waiting to answer a hidden window failed with %ld.",
                              static_cast<long>(status));
  }
  wake();
}

std::shared_ptr<desktop::compositor::Scanout> Screen::scanout(const Output &output,
                                                              uint32_t &window) const {
  const auto *buffer = output.scene.sole(&window);
  if (!buffer || !buffer->scanout || buffer->scanout->refused) {
    return nullptr;
  }
  return buffer->scanout;
}

void Screen::record(Output &output, const Pass &pass) {
  if (output.passes.size() == kPassesKept) {
    output.passes.pop_front();
  }
  output.passes.push_back(pass);
}

void Screen::answer(Output &output, uint64_t pass, uint64_t presented) {
  auto deadline =
      (presented && onGpu(output) && !output.dark) ? output.pacing.deadline(monotonicNow()) : 0;

  // By identifier, because a client can close its channel while a rectangle of its frame is in
  // flight and reap() is then free to take the window away. A window not on the screen was answered
  // without being shown. Each window answers only what this output's passes carried.
  auto key = keyOf(output);
  for (auto &entry : windows_) {
    auto shown = visible(entry.service->identifier());
    services(entry, [&](WindowService &service) {
      service.presented(key, pass, shown ? presented : 0, shown ? deadline : 0);
    });
  }
  // What the panel's backlight waited to rise for is on the screen.
  if (output.extendedPass && (pass >= output.extendedPass) && presented) {
    output.extendedPass = 0;
    followHeadroom(output);
  }
  std::erase_if(output.redrawing, [pass](Redraw &redraw) {
    auto due = redraw.carried && (redraw.carried <= pass);
    if (due) {
      redraw.context.reply();
    }
    return due;
  });
}

void Screen::composed(Output &output, uint64_t pass) {
  auto deadline = output.dark ? 0 : output.pacing.deadline(monotonicNow());
  auto key = keyOf(output);
  for (auto &entry : windows_) {
    auto shown = visible(entry.service->identifier());
    services(entry,
             [&](WindowService &service) { service.composed(key, pass, shown ? deadline : 0); });
  }
}

void Screen::shown(Output &output, uint64_t present) {
  auto now = monotonicNow();
  std::vector<Queued> done;
  while (!output.presentsQueued.empty() && (output.presentsQueued.front().present <= present)) {
    done.push_back(std::move(output.presentsQueued.front()));
    output.presentsQueued.pop_front();
  }

  // The GPU time Graphite reports is the newest finished frame's, which is the last of these to
  // have drawn. Passes that drew nothing share its present and have no record.
  auto gpu = output.gpu->collectGpuMicroseconds();
  uint64_t due = 0;
  for (auto entry = done.rbegin(); entry != done.rend(); ++entry) {
    if (entry->record) {
      entry->record->gpu = gpu;
      due = entry->due;
      break;
    }
  }

  // Told what reached the screen before anything is answered, so each answer's deadline is
  // predicted from this present, and says when it was shown as the Pacing has it, which a time
  // counted from it is compared with. A buffer the display would not show moved nothing.
  auto refused = output.gpu->takeRefused();
  auto at = output.gpu->shownAt();
  if (!refused && at) {
    output.pacing.shown(at, due);
  }
  auto presented = (refused || !at) ? now : output.pacing.refresh();

  uint64_t upTo = 0;
  for (auto &queued : done) {
    if (queued.record) {
      queued.record->present = static_cast<uint32_t>(now - queued.composited);
      if (!refused) {
        queued.record->missed = output.pacing.landed(queued.refresh, presented);
      }

      // A buffer shown as it is cost nothing to draw, so says nothing of what drawing costs. The
      // GPU's time is the newest frame's, and it is absent if that frame has not finished.
      if (!queued.record->scannedOut) {
        output.lastGpu = queued.record->gpu ? queued.record->gpu : output.lastGpu;
        output.pacing.drew(queued.cost + output.lastGpu);
      }
      record(output, *queued.record);
    }
    upTo = queued.pass;
  }
  if (upTo) {
    answer(output, upTo, presented);
    if (output.snapshotPass && (upTo >= output.snapshotPass)) {
      output.snapshotPass = 0;
    }
  }

  // A buffer the display would not show as it is left the screen as it was, older than the passes
  // just answered, so everything is composed again. The window's other buffers are each tried once.
  if (refused) {
    if (output.scanning &&
        (std::exchange(output.refusalLogged, output.scanning) != output.scanning)) {
      const auto *entry = entryFor(output.scanning);
      desktop::base::logInfo("The display would not show %s's buffer as it is; it is composed.",
                             entry && !entry->application.empty() ? entry->application.c_str()
                                                                  : "a program");
    }
    const auto &area = output.scene.output();
    output.scene.damage(Rectangle{0, 0, area.width, area.height});
  }

  // An image came free, and damage waiting for the queue to empty can be drawn, at the refresh
  // the Pacing predicts from this one.
  output.awaitingImage = false;
  if (output.presentsQueued.empty()) {
    wake(output);
  }

  // A blank waiting for the queue to empty can go ahead.
  if (output.blankWhenShown && output.presentsQueued.empty()) {
    output.blankWhenShown = false;
    executor_.spawn(setBlank());
  }
}

desktop::base::Task Screen::watchPresents(Output &output) {
  // Held here, so the output may replace its backend while this awaits the one it watches.
  auto backend = output.gpu;
  for (;;) {
    auto present = co_await backend->shown();
    if (!present) {
      break;
    }
    shown(output, present);
  }

  // Presents ended: close() was called, which answered what was queued, or a present failed.
  if ((output.gpu == backend) && onGpu(output) && backend->failed()) {
    fallBack(output, "a present could not be shown");
    wake(output);
  }
}

void Screen::showing(bool framebuffer, bool flushedHere) {
  showing(out(), framebuffer, flushedHere);
}

void Screen::showing(Output &output, bool framebuffer, bool flushedHere) {
  // On the GPU the compositor never flushes, so the framebuffer on the screen is another program's:
  // it flushed, or the image it showed went away. A whole redraw presents the compositor's picture
  // again. Another program's image showing is left alone until it goes, rather than fought over.
  //
  // On the CPU the framebuffer is the compositor's picture, in memory every Display client maps, so
  // a flush through another connection may have written over it.
  auto ours = onGpu(output) ? !framebuffer : (!framebuffer || flushedHere);
  if (ours) {
    return;
  }

  const auto &area = output.scene.output();
  output.scene.damage(Rectangle{0, 0, area.width, area.height});
  wake(output);
}

void Screen::touched() {
  if (idle_.touch(monotonicNow())) {
    desktop::base::logInfo("Input woke the screen.");
    out().blankWhenShown = false;
    executor_.spawn(setBlank());
  }
  countDown(false);
}

void Screen::light() {
  if (idle_.light(monotonicNow())) {
    desktop::base::logInfo("The screen was lit for something that needs a person.");
    out().blankWhenShown = false;
    executor_.spawn(setBlank());
  }
  countDown(false);
}

void Screen::lid(bool open) {
  if (!out().blankable || out().display == nullptr) {
    return;
  }
  lidOpen_ = open;
  // With another display in use, the lid takes the built-in display away and brings it back, and
  // Idle never hears it close.
  followLid();
  if (lidAway_) {
    countDown(true);
    return;
  }
  if (idle_.lid(open, monotonicNow())) {
    desktop::base::logInfo("The lid %s; %s the screen.", open ? "opened" : "closed",
                           open ? "lighting" : "blanking");
    if (open) {
      out().blankWhenShown = false;
      executor_.spawn(setBlank());
    } else {
      darken();
    }
  }
  countDown(true);
}

void Screen::followLid() {
  auto &panel = out();
  auto others = false;
  for (uint32_t key = 1; key < outputs_.size(); ++key) {
    const auto &output = outputAt(key);
    others = others || (output.active && output.surface && !output.builtIn);
  }
  auto away = panel.builtIn && lidOpen_ && !*lidOpen_ && others;
  if (away == lidAway_) {
    return;
  }

  auto now = monotonicNow();
  if (away) {
    desktop::base::logInfo("The lid is closed with another display in use; the built-in display "
                           "goes dark and its workspaces to the others.");
    const auto *shown = workspaces_.shownOn(0);
    panel.heldFocus = shown && shown->holds(seat_.focus());
    lidAway_ = true;
    // The others light if the lid had blanked them, and the built-in display goes dark alone.
    (void)idle_.lid(true, now);
    panel.dark = true;
    if (onGpu(panel) && !panel.presentsQueued.empty()) {
      panel.blankWhenShown = true;
    } else {
      executor_.spawn(setBlank());
    }
  } else {
    lidAway_ = false;
    if (*lidOpen_) {
      desktop::base::logInfo("The lid opened; the built-in display gets its workspaces back.");
      panel.blankWhenShown = false;
      executor_.spawn(setBlank());
    } else {
      // The other displays went with the lid closed, which then blanks everything as without them.
      desktop::base::logInfo("No other display is in use with the lid closed; blanking.");
      if (idle_.lid(false, now)) {
        darken();
      }
    }
  }
  arrangeOutputs();
  arrange();
  wake();
  // A countdown the lid stopped would otherwise wait on a cancelled timer, and input moves no
  // deadline a running countdown waits on.
  countDown(true);
}

void Screen::blankAfter(uint64_t timeout, uint64_t locked) {
  idle_.setTimeout(timeout, locked);
  countDown(true);
}

void Screen::countDown(bool moved) {
  // Input alone can only end a dim, so a stream of it reads no clock here.
  if (moved || dimmed_) {
    followDim();
  }
  if (!out().blankable || out().display == nullptr) {
    return;
  }

  auto deadline = idle_.deadline();
  if (idleWatching_) {
    // Arming again replaces the deadline the running wait is bound to; cancelling leaves it waiting
    // for a deadline that never comes, until the next arm.
    if (!moved) {
      return;
    }
    if (deadline) {
      idleTimer_.set(desktop::base::Deadline(std::chrono::microseconds(*idle_.due(monotonicNow()))),
                     std::chrono::microseconds(kIdleSlack));
    } else {
      idleTimer_.cancel();
    }
    return;
  }

  if (deadline) {
    // Created here rather than in watchIdle, which is queued, so a timeout changed before it starts
    // finds a timer to arm.
    if (!idleTimer_.valid()) {
      try {
        idleTimer_ = desktop::base::Timer::create();
      } catch (const std::exception &thrown) {
        desktop::base::logWarning("Could not make the idle timer (%s); the screen stays lit.",
                                  thrown.what());
        out().blankable = false;
        return;
      }
    }
    idleWatching_ = true;
    executor_.spawn(watchIdle());
  }
}

desktop::base::Task Screen::watchIdle() {
  for (auto due = idle_.due(monotonicNow()); out().blankable && due;
       due = idle_.due(monotonicNow())) {
    idleTimer_.set(desktop::base::Deadline(std::chrono::microseconds(*due)),
                   std::chrono::microseconds(kIdleSlack));
    auto status = co_await desktop::base::Awaitable(executor_, idleTimer_.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logError("Waiting for the screen to go idle failed with %ld.",
                              static_cast<long>(status));
      break;
    }

    // Input since arming moved the deadline later, and the loop waits for that one instead.
    followDim();
    if (idle_.expire(monotonicNow())) {
      desktop::base::logInfo("No input for the idle timeout; blanking the screen.");
      darken();
    }
  }

  // Input lights the screen and starts another countdown.
  idleWatching_ = false;
}

void Screen::darken() {
  cancelSelecting();
  // Pointer capture hides the cursor, which the press that lights the screen would need; keyboard
  // capture costs nothing while the screen is dark, so it stays.
  {
    std::vector<Delivery> deliveries;
    seat_.releasePointer(deliveries);
    deliver(deliveries);
    recursor();
  }
  out().dark = true;
  if (onGpu(out()) && !out().presentsQueued.empty()) {
    out().blankWhenShown = true;
  } else {
    executor_.spawn(setBlank());
  }
}

desktop::base::Task Screen::setBlank() {
  if (out().blanking || !out().blankable || out().display == nullptr) {
    co_return;
  }
  out().blanking = true;
  for (;;) {
    auto blanked = idle_.blank() || lidAway_;
    // A close during an unblank still waits for any queued GPU presents before blanking.
    if (blanked && out().blankWhenShown) {
      break;
    }
    auto request = out().display->blankRequest();
    request.setBlanked(blanked);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      // After a failed unblank the screen may still be dark, but another request would fail too.
      desktop::base::logWarning("The display could not %s (%ld); display blanking is off.",
                                blanked ? "blank" : "unblank",
                                static_cast<long>(answered.status()));
      out().blankable = false;
      out().blankWhenShown = false;
      out().dark = false;
      idle_.fail();
      followDim();
      wake();
      break;
    }
    if (blanked != (idle_.blank() || lidAway_)) {
      continue;
    }
    if (!blanked) {
      // What was damaged while the display was dark is drawn now that it can be shown, on the GPU
      // if the output was lit again while dark.
      out().dark = false;
      if (!rejoinGpu(out()) && (out().scene.dirty() || out().scene.animating())) {
        wake();
      }
    }
    break;
  }

  // The other outputs follow the first, as best they can: one that refuses stays as it is. One
  // composing on the GPU goes dark at once, drawing nothing more, and blanks once its queued
  // presents are shown, which runs this again.
  for (size_t index = 1; index < outputs_.size(); ++index) {
    auto &other = *outputs_[index];
    auto blank = idle_.blank();
    if (!other.active || !other.display || ((other.blanked == blank) && (other.dark == blank))) {
      continue;
    }
    if (blank) {
      other.dark = true;
      if (onGpu(other) && !other.presentsQueued.empty()) {
        other.blankWhenShown = true;
        continue;
      }
    }
    other.blankWhenShown = false;
    auto request = other.display->blankRequest();
    request.setBlanked(blank);
    auto answered = co_await request.send();
    // Put out meanwhile, which ended its blanking (modeChanged).
    if (!other.active) {
      continue;
    }
    if (answered.ok()) {
      other.blanked = blank;
      other.dark = blank;
    } else {
      other.dark = other.blanked;
    }
    if (!other.dark && !rejoinGpu(other)) {
      wake(other);
    }
  }
  out().blanking = false;
}

void Screen::probeBacklight() {
  if (out().display == nullptr) {
    backlight_ = Backlight::kAbsent;
    return;
  }
  ++backlightProbes_;
  backlight_ = Backlight::kUnknown;
  dimmest_ = 0;
  aimBacklight(0);
  if (!brightening_) {
    brightening_ = true;
    executor_.spawn(sendBrightness());
  }
}

void Screen::followDim() {
  auto dimmed = out().blankable && idle_.dimmed(monotonicNow());
  if (idle_.blank() || (dimmed == dimmed_)) {
    return;
  }
  dimmed_ = dimmed;
  aimBacklight(dimmed ? desktop::compositor::kBacklightDimming
                      : desktop::compositor::kBacklightRamp);
}

void Screen::aimBacklight(uint64_t duration) {
  if (!brightnessPercent_) {
    return;
  }
  auto aim =
      static_cast<float>(*brightnessPercent_ * (dimmed_ ? desktop::compositor::kDimmedShare : 1));
  if (duration && (backlight_ == Backlight::kPresent) && !out().dark && !backlightTimer_.valid()) {
    try {
      backlightTimer_ = desktop::base::Timer::create();
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("Could not make the backlight's timer (%s); it changes at once.",
                                thrown.what());
    }
  }
  if (!duration || (backlight_ != Backlight::kPresent) || out().dark || !backlightTimer_.valid()) {
    lit_.set(aim);
    sendBacklight();
    return;
  }
  lit_.to(aim, monotonicNow(), duration);
  if (lit_.moving() && !std::exchange(movingBacklight_, true)) {
    executor_.spawn(moveBacklight());
  }
}

desktop::base::Task Screen::moveBacklight() {
  while (lit_.moving()) {
    lit_.sample(monotonicNow());
    sendBacklight();
    if (!lit_.moving()) {
      break;
    }
    backlightTimer_.set(desktop::base::Deadline(
        std::chrono::microseconds(monotonicNow() + desktop::compositor::kBacklightStep)));
    (void)co_await desktop::base::Awaitable(executor_, backlightTimer_.handle());
  }
  movingBacklight_ = false;
}

void Screen::sendBacklight() {
  if (!brightnessPercent_) {
    return;
  }
  auto level = desktop::compositor::brightnessLevel(lit_.value);
  if (auto room = out().headroom.now(); (room > 1) && (dimmest_ > 0)) {
    auto light = (dimmest_ + (1 - dimmest_) * level / 0xffff) * room;
    level = static_cast<uint16_t>(
        std::lround(std::clamp((light - dimmest_) / (1 - dimmest_), 0.0, 1.0) * 0xffff));
  }
  brightness_ = level;

  // Before the probe has answered, its task sends this once it has.
  if ((backlight_ == Backlight::kPresent) && !brightening_) {
    brightening_ = true;
    executor_.spawn(sendBrightness());
  }
}

namespace {
// The night light eases from one temperature to another in this many even steps of mireds, a
// millionth over kelvin, this far apart; and works out again whether it is night at least this
// often, since the timer it waits on counts no time asleep and a machine without ACPI says nothing
// of waking (Screen::woke).
constexpr int kNightSteps = 10;
constexpr uint64_t kNightStepMicroseconds = 400'000;
constexpr int64_t kNightRecheckSeconds = 30 * 60;
constexpr const char *kZoneTable = "/Desktop/Data/Zoneinfo/zone1970.tab";

// Days since the epoch to the day of the year, from 1.
int dayOfYear(int64_t day) {
  auto seconds = static_cast<time_t>(day * 86400);
  tm calendar{};
  gmtime_r(&seconds, &calendar);
  return calendar.tm_yday + 1;
}
} // namespace

void Screen::nightLight(const NightSettings &settings) {
  auto first = !nightFollowing_ && (nightKelvin_ == desktop::display::color::kNeutralKelvin);
  if ((settings == night_) && !first) {
    return;
  }
  night_ = settings;
  if (night_.mode == NightSettings::Mode::kSunset && !place_) {
    desktop::base::logInfo("The night light follows its hours: zone1970.tab places no sunset for "
                           "the time zone %s.",
                           zone_.empty() ? "UTC" : zone_.c_str());
  }
  if (nightFollowing_) {
    recheckNight();
  } else {
    // Marked now, since a spawned task starts on a later turn and more changes may come first.
    nightFollowing_ = true;
    executor_.spawn(followNight());
  }
}

void Screen::timeZone(std::string zone) {
  if ((zone == zone_) && place_) {
    return;
  }
  zone_ = std::move(zone);
  place_.reset();
  if (auto *file = fopen(kZoneTable, "r")) {
    std::string table;
    char block[4096];
    for (size_t read; (read = fread(block, 1, sizeof(block), file)) > 0;) {
      table.append(block, read);
    }
    fclose(file);
    place_ = desktop::compositor::night::placeOf(table, zone_);
  } else {
    desktop::base::logWarning("Could not read %s, which places the night light's sunset.",
                              kZoneTable);
  }
  recheckNight();
}

void Screen::woke() { recheckNight(); }

void Screen::recheckNight() {
  if (nightFollowing_) {
    nightTimer_.set(desktop::base::Deadline(std::chrono::microseconds(monotonicNow())));
  }
}

desktop::compositor::night::State Screen::nightNow() const {
  auto now = static_cast<int64_t>(time(nullptr));
  switch (night_.mode) {
  case NightSettings::Mode::kOff:
    return {};
  case NightSettings::Mode::kSunset:
    if (place_) {
      return desktop::compositor::night::bySun(now, *place_, dayOfYear);
    }
    [[fallthrough]];
  case NightSettings::Mode::kHours:
    break;
  }
  auto seconds = static_cast<time_t>(now);
  tm local{};
  localtime_r(&seconds, &local);
  return desktop::compositor::night::byHours(now, local.tm_hour * 60 + local.tm_min, local.tm_sec,
                                             night_.from, night_.to);
}

// Works out whether it is night, eases every output's warmth there if it changed, and waits for the
// next change, a settings change setting the timer off early. Ends once the night light is off and
// every output neutral, so it costs no wakeups then.
desktop::base::Task Screen::followNight() {
  using desktop::display::color::kNeutralKelvin;
  try {
    if (!nightTimer_.valid()) {
      nightTimer_ = desktop::base::Timer::create();
    }
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not make the night light's timer (%s).", thrown.what());
    nightFollowing_ = false;
    co_return;
  }
  for (;;) {
    auto state = nightNow();
    auto target = state.night ? night_.kelvin : kNeutralKelvin;
    if (target != nightKelvin_) {
      auto from = 1e6 / nightKelvin_;
      auto to = 1e6 / target;
      for (int step = 1; step <= kNightSteps; ++step) {
        nightKelvin_ =
            step == kNightSteps ? target : 1e6 / (from + (to - from) * step / kNightSteps);
        for (auto &output : outputs_) {
          recolor(*output);
        }
        if (step < kNightSteps) {
          nightTimer_.set(desktop::base::Deadline(
              std::chrono::microseconds(monotonicNow() + kNightStepMicroseconds)));
          (void)co_await desktop::base::Awaitable(executor_, nightTimer_.handle());
        }
      }
      if (target == kNeutralKelvin) {
        desktop::base::logInfo("The night light is off.");
      } else {
        desktop::base::logInfo("The night light is on, white at %.0f K.", target);
      }
    }
    if (night_.mode == NightSettings::Mode::kOff) {
      break;
    }
    auto now = static_cast<int64_t>(time(nullptr));
    auto wait = state.changes ? std::max<int64_t>(*state.changes - now, 0) : kNightRecheckSeconds;
    wait = std::min(wait, kNightRecheckSeconds) + 1;
    nightTimer_.set(desktop::base::Deadline(std::chrono::microseconds(
                        monotonicNow() + static_cast<uint64_t>(wait) * 1'000'000)),
                    std::chrono::microseconds(1'000'000));
    auto status = co_await desktop::base::Awaitable(executor_, nightTimer_.handle());
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logError("Waiting for the night light's next change failed with %ld.",
                              static_cast<long>(status));
      break;
    }
  }
  nightFollowing_ = false;
}

void Screen::brighten(double percent) {
  if (backlight_ == Backlight::kAbsent) {
    return;
  }
  percent = std::clamp(percent, 0.0, 100.0);
  if (brightnessPercent_ == percent) {
    return;
  }
  brightnessPercent_ = percent;
  ++brightnessGeneration_;
  aimBacklight(desktop::compositor::kBacklightRamp);
  if (backlight_ == Backlight::kPresent) {
    answerBrightness();
    // How far the backlight can still rise is another amount.
    composeWindows(out());
    followHeadroom(out());
  }
}

void Screen::powered(bool onBattery) {
  onBattery_ = onBattery;
  composeWindows(out());
  followHeadroom(out());
}

void Screen::lockSession() {
  if (locked_) {
    return;
  }
  locked_ = true;
  ++lockedGeneration_;
  lockedFocus_ = seat_.focus();
  idle_.lock(true, monotonicNow());
  countDown(true);

  // A secret copied, such as a password, does not outlast the person leaving.
  if (const auto *current = history_.current();
      current && (current->keep == desktop::window::ClipboardKeep::kSecret)) {
    history_.clear();
    clipboardChanged();
  }

  // Nothing is dragged, captured or selected across the lock: every window but the lock screen
  // goes.
  cancelDrag();
  cancelSelecting();
  // Nor does a slide go on, whose pictures show windows.
  for (auto &output : outputs_) {
    output->scene.settleWorkspace();
  }
  std::vector<Delivery> deliveries;
  seat_.releasePointer(deliveries);
  seat_.releaseKeyboard(deliveries);
  deliver(deliveries);
  arrange(lockWindow_);
  answerLocked();
  desktop::base::logInfo("The session is locked.");
  wake();
}

void Screen::unlockSession() {
  if (!locked_) {
    return;
  }
  locked_ = false;
  ++lockedGeneration_;
  idle_.lock(false, monotonicNow());
  countDown(true);
  const auto *had = entryFor(lockedFocus_);
  arrange((had && !had->gone()) ? lockedFocus_ : 0);
  answerLocked();
  desktop::base::logInfo("The session is unlocked.");
  wake();
}

void Screen::locked(desktop::rpc::Compositor::LockedContext context) {
  auto since = context.params().getSince();
  lockedWaits_.push_back({std::move(context), since});
  answerLocked();
}

void Screen::holdDisplay(std::vector<uint64_t> sessions, const desktop::base::rpc::Server *from) {
  std::ranges::sort(sessions);
  sessions.erase(std::unique(sessions.begin(), sessions.end()), sessions.end());
  displayHolders_ = std::move(sessions);
  displayHoldersFrom_ = from;
  followDisplayHolders();
}

void Screen::displayHolders(desktop::rpc::Compositor::DisplayHoldersContext context) {
  auto seen = context.params().getSeen();
  displayHoldersWaits_.push_back({std::move(context), seen});
  answerDisplayHolders();
}

void Screen::followDisplayHolders() {
  std::vector<uint64_t> showing;
  for (auto session : displayHolders_) {
    if (std::ranges::any_of(windows_, [&](const Entry &entry) {
          return entry.session == session && visible(entry.service->identifier());
        })) {
      showing.push_back(session);
    }
  }
  if (showing != displayShowing_) {
    displayShowing_ = std::move(showing);
    ++displayShowingCount_;
    answerDisplayHolders();
  }
  rankPrograms();
  if (idle_.hold(!displayShowing_.empty(), monotonicNow())) {
    countDown(true);
  }
}

void Screen::answerDisplayHolders() {
  std::erase_if(displayHoldersWaits_, [this](DisplayHoldersWait &wait) {
    if (wait.seen == displayShowingCount_) {
      return false;
    }
    wait.context.results().setCount(displayShowingCount_);
    auto showing = wait.context.results().initShowing(displayShowing_.size());
    for (unsigned index = 0; index < displayShowing_.size(); ++index) {
      showing.set(index, displayShowing_[index]);
    }
    wait.context.reply();
    return true;
  });
}

bool Screen::offerBarItem(std::string application, uint64_t session, bool interrupts,
                          desktop::base::Channel item) {
  if (offeredItems_.size() >= kMostOfferedItems) {
    return false;
  }
  offeredItems_.push_back({std::move(application), session, interrupts, std::move(item)});
  answerBarItem();
  return true;
}

void Screen::nextBarItem(desktop::rpc::Compositor::NextBarItemContext context) {
  if (barItemWait_) {
    context.fail(desktop::SystemCallError::kNotReady);
    return;
  }
  barItemWait_.emplace(std::move(context));
  answerBarItem();
}

void Screen::answerBarItem() {
  if (!barItemWait_ || offeredItems_.empty()) {
    return;
  }
  auto offered = std::move(offeredItems_.front());
  offeredItems_.pop_front();
  auto &context = *barItemWait_;
  context.results().setApplication(offered.application.c_str());
  context.results().setSession(offered.session);
  context.results().setInterrupts(offered.interrupts);
  context.handles.item = std::move(offered.item);
  context.reply();
  barItemWait_.reset();
}

void Screen::setPlayback(const desktop::base::rpc::Server *from, uint64_t program,
                         desktop::compositor::MediaPlayers::Playback playback) {
  auto &keys = mediaKeys_[from];
  if (playback == desktop::compositor::MediaPlayers::Playback::kNone) {
    keys.pressed.clear();
  }
  players_.report(from, program, playback);
  playersChanged();
}

void Screen::mediaKey(desktop::rpc::Compositor::MediaKeyContext context) {
  auto &keys = mediaKeys_[context.replyTarget().server];
  if (keys.wait) {
    context.fail(desktop::SystemCallError::kNotReady);
    return;
  }
  keys.wait.emplace(std::move(context));
  answerMediaKey(keys);
}

// A program that has ended stays listed until its connection is reaped, and cannot take a key.
void Screen::dropEndedPlayers() {
  std::vector<const desktop::base::rpc::Server *> ended;
  for (const auto &[server, keys] : mediaKeys_) {
    if (server->finished()) {
      ended.push_back(server);
    }
  }
  for (const auto *server : ended) {
    players_.gone(server);
  }
  playersChanged();
}

void Screen::pressMediaKey(::MediaKey key) {
  dropEndedPlayers();
  if (const auto *chosen = players_.chosen(focusedSession())) {
    giveMediaKey(static_cast<const desktop::base::rpc::Server *>(chosen), key);
  }
}

void Screen::pausePlayback() {
  dropEndedPlayers();
  for (const auto *player : players_.playing()) {
    giveMediaKey(static_cast<const desktop::base::rpc::Server *>(player), ::MediaKey::PLAY_PAUSE);
  }
}

void Screen::pressRemote(::RemoteButton button) {
  switch (button) {
  case ::RemoteButton::PLAY:
    dropEndedPlayers();
    if (players_.playing().empty()) {
      pressMediaKey(::MediaKey::PLAY_PAUSE);
    }
    break;
  case ::RemoteButton::PAUSE:
    pausePlayback();
    break;
  case ::RemoteButton::STOP:
    pressMediaKey(::MediaKey::STOP);
    break;
  case ::RemoteButton::NEXT:
    pressMediaKey(::MediaKey::NEXT);
    break;
  case ::RemoteButton::PREVIOUS:
    pressMediaKey(::MediaKey::PREVIOUS);
    break;
  }
}

void Screen::playing(desktop::rpc::Compositor::PlayingContext context) {
  auto waits = context.params().getSince() == playingGeneration_;
  PlayingWait wait{std::move(context)};
  if (waits) {
    playingWaits_.push_back(std::move(wait));
  } else {
    answerPlaying(wait);
  }
}

void Screen::answerPlaying(PlayingWait &wait) {
  wait.context.results().setPlaying(playing_);
  wait.context.results().setGeneration(playingGeneration_);
  wait.context.reply();
}

// What the players say has changed, or one is gone.
void Screen::playersChanged() {
  if (std::exchange(playing_, !players_.playing().empty()) == playing_) {
    return;
  }
  if (!++playingGeneration_) {
    ++playingGeneration_;
  }
  for (auto &wait : std::exchange(playingWaits_, {})) {
    answerPlaying(wait);
  }
}

void Screen::giveMediaKey(const desktop::base::rpc::Server *player, ::MediaKey key) {
  auto &keys = mediaKeys_[player];
  if (keys.pressed.size() < kMostMediaKeys) {
    keys.pressed.push_back(key);
  }
  answerMediaKey(keys);
}

void Screen::answerMediaKey(MediaKeys &keys) {
  if (!keys.wait || keys.pressed.empty()) {
    return;
  }
  keys.wait->results().setKey(keys.pressed.front());
  keys.pressed.pop_front();
  keys.wait->reply();
  keys.wait.reset();
}

void Screen::answerLocked() {
  std::erase_if(lockedWaits_, [this](LockedWait &wait) {
    if (wait.since == lockedGeneration_) {
      return false;
    }
    wait.context.results().setLocked(locked_);
    wait.context.results().setGeneration(lockedGeneration_);
    wait.context.reply();
    return true;
  });
}

void Screen::brightness(desktop::rpc::Compositor::BrightnessContext context) {
  auto since = context.params().getSince();
  brightnessWaits_.push_back({std::move(context), since});
  answerBrightness();
}

bool Screen::refuseBrightness(desktop::rpc::Compositor::SetBrightnessContext &context) {
  if (backlight_ != Backlight::kPresent) {
    context.fail(desktop::SystemCallError::kNoCall);
    return true;
  }
  if (!std::isfinite(context.params().getPercent())) {
    context.fail(desktop::SystemCallError::kInvalid);
    return true;
  }
  return false;
}

void Screen::answerBrightness() {
  if (backlight_ == Backlight::kUnknown) {
    return;
  }
  if (brightened_) {
    brightened_();
  }
  std::erase_if(brightnessWaits_, [this](BrightnessWait &wait) {
    if (backlight_ == Backlight::kAbsent) {
      wait.context.fail(desktop::SystemCallError::kNoCall);
      return true;
    }
    if (wait.since == brightnessGeneration_) {
      return false;
    }
    wait.context.results().setPercent(*brightnessPercent_);
    wait.context.results().setGeneration(brightnessGeneration_);
    wait.context.reply();
    return true;
  });
}

desktop::base::Task Screen::sendBrightness() {
  for (;;) {
    if (backlight_ == Backlight::kUnknown) {
      auto probe = backlightProbes_;
      auto answered = co_await out().display->brightnessRequest().send();
      if (probe != backlightProbes_) {
        continue;
      }
      if (answered.ok()) {
        backlight_ = Backlight::kPresent;
        double dimmest = answered.results().getDimmest();
        dimmest_ = (dimmest > 0) && (dimmest < 1) ? dimmest : 0;
        // Without a saved brightness, the one firmware left.
        if (!brightnessPercent_) {
          brightnessPercent_ =
              desktop::compositor::brightnessPercent(answered.results().getLevel());
          lit_.set(static_cast<float>(*brightnessPercent_));
        }
      } else {
        backlight_ = Backlight::kAbsent;
        brightness_.reset();
        if (answered.status() == desktop::SystemCallError::kNoCall) {
          desktop::base::logInfo("The display has no backlight to set the brightness of.");
        } else {
          desktop::base::logWarning("Asking the display for its brightness failed with %ld; "
                                    "brightness is left alone.",
                                    static_cast<long>(answered.status()));
        }
      }
      answerBrightness();
      composeWindows(out());
      followHeadroom(out());
      noticeOutputs();
    }

    while ((backlight_ == Backlight::kPresent) && brightness_) {
      auto request = out().display->setBrightnessRequest();
      request.setLevel(*brightness_);
      brightness_.reset();
      auto answered = co_await request.send();
      if (answered.ok()) {
        continue;
      }
      // The display answered the probe, so this is a failure rather than a missing backlight.
      desktop::base::logWarning("The display could not set its brightness (%ld); brightness is "
                                "left alone.",
                                static_cast<long>(answered.status()));
      backlight_ = Backlight::kAbsent;
      answerBrightness();
    }
    // Asked again meanwhile, since the first output shows another display.
    if (backlight_ != Backlight::kUnknown) {
      break;
    }
  }
  brightening_ = false;
}

// The interface clients open. It only hands out windows; each window is its own channel.
// One caller's connection. Each has its own, since the windows it makes are for the program the
// Loader said opened it.
class CompositorService : public desktop::rpc::Compositor::Service {
public:
  CompositorService(Screen &screen, DisplaySettings &settings, std::string application,
                    uint64_t session, desktop::base::Process payer, bool desktop, bool trusted,
                    bool automate, bool displays, bool activate, bool lock,
                    std::vector<uint64_t> launchers, bool clipboard, bool screenshots, bool bar,
                    bool media, bool interrupt, bool crashes, bool insert, bool kept)
      : screen_(screen), settings_(settings), application_(std::move(application)),
        session_(session), launchers_(std::move(launchers)),
        payer_(payer.valid() ? std::make_shared<const desktop::base::Process>(std::move(payer))
                             : nullptr),
        desktop_(desktop), trusted_(trusted), automate_(automate), displays_(displays),
        activate_(activate), lock_(lock), clipboard_(clipboard), screenshots_(screenshots),
        bar_(bar), media_(media), interrupt_(interrupt), crashes_(crashes), insert_(insert),
        kept_(kept) {
    screen_.noteLaunchers(session_, launchers_);
  }

  desktop::base::rpc::Handled createWindow(CreateWindowContext context) override {
    screen_.reap();

    // The panel and an overlay placed by its client are drawn where no other window can cover them,
    // and are the desktop's. The trusted window is the Policy service's alone, and one at a time.
    if (context.params().getRole() == ::WindowRole::TRUSTED) {
      if (!trusted_) {
        desktop::base::logWarning("%s may not make a trusted window: it was not given "
                                  "windows:trusted.",
                                  application_.c_str());
        context.fail(desktop::SystemCallError::kAccessDenied);
        co_return;
      }
      if (screen_.trustedOpen()) {
        context.fail(desktop::SystemCallError::kBusy);
        co_return;
      }
    } else if (context.params().getRole() == ::WindowRole::LOCK) {
      if (!lock_) {
        desktop::base::logWarning("%s may not make a lock screen: it was not given windows:lock.",
                                  application_.c_str());
        context.fail(desktop::SystemCallError::kAccessDenied);
        co_return;
      }
      if (screen_.lockOpen()) {
        context.fail(desktop::SystemCallError::kBusy);
        co_return;
      }
    } else if ((context.params().getRole() != ::WindowRole::TILED) &&
               !allowed(context, "make a panel or overlay")) {
      co_return;
    }

    // Only a tiled window can ask to be fullscreen or float: the panel and overlays are outside
    // the tree, with no normal placement to go back to.
    auto role = context.params().getRole();
    auto presentation = context.params().getPresentation();
    auto known = presentation == ::Presentation::NORMAL ||
                 presentation == ::Presentation::FULLSCREEN ||
                 presentation == ::Presentation::FLOATING;
    if (!known || (presentation != ::Presentation::NORMAL && role != ::WindowRole::TILED)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    auto title = context.params().getTitle();
    if (!desktop::text::valid({title.cStr(), title.size()})) {
      context.fail(desktop::SystemCallError::kIllegalSequence);
      co_return;
    }

    // A placement means something only for a tiled window, and only to the program it was left for.
    auto placement = role == ::WindowRole::TILED ? context.params().getPlacement() : 0;
    // Only a tiled window is for an entry: what it is for decides where it goes back to.
    std::string entry = role == ::WindowRole::TILED ? context.params().getEntry().cStr() : "";
    auto application = screen_.applicationFor(application_, entry);
    // Nothing is kept for a program not opened as itself, so none of the windows asleep is its.
    std::string_view restore;
    if (kept_ && (role == ::WindowRole::TILED)) {
      restore = {context.params().getRestore().cStr(), context.params().getRestore().size()};
    }
    auto window = screen_.createWindow(
        title.cStr(), role, application, session_, payer_, 0, 0, {}, false, presentation, nullptr,
        false, false, false, context.params().getOutput(), placement,
        {launchers_, desktop_, interrupt_, kept_}, Screen::placedAs(application_, entry),
        restore.empty() ? 0 : screen_.asleepAs(application_, restore));
    if (!window.isValid()) {
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }

    context.handles.window = desktop::base::Channel(window);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled closeAll(CloseAllContext context) override {
    if (!allowed(context, "close every window")) {
      co_return;
    }
    (void)co_await screen_.keepForStop();
    screen_.reap();

    auto asked = screen_.closeAllWindows();
    desktop::base::logInfo("Asked %u window(s) to close.", asked);
    context.results().setWindows(asked);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled passes(PassesContext context) override {
    auto params = context.params();
    auto found = screen_.passesSince(params.getOutput(), params.getSince());
    if (!found) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    auto list = context.results().initPasses(static_cast<unsigned>(found->size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      const auto &pass = (*found)[index];
      auto entry = list[index];
      entry.setSequence(pass.sequence);
      entry.setBegan(pass.began);
      entry.setCompositeMicroseconds(pass.composite);
      entry.setPresentMicroseconds(pass.present);
      entry.setRectangles(pass.rectangles);
      entry.setPixels(pass.pixels);
      entry.setGpuMicroseconds(pass.gpu);
      entry.setScannedOut(pass.scannedOut);
      entry.setMarginMicroseconds(pass.margin);
      entry.setMissedRefresh(pass.missed);
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled redraw(RedrawContext context) override {
    screen_.redraw(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled memory(MemoryContext context) override {
    auto found = screen_.gpuMemory();
    auto memory = context.results().initMemory();
    auto graphite = [](::GraphiteMemory::Builder into,
                       const desktop::drawing::GraphiteMemory &from) {
      into.setKept(from.kept);
      into.setUnused(from.unused);
      into.setBudget(from.budget);
    };
    memory.setOnGpu(found.device.has_value());
    if (found.device) {
      graphite(memory.initContext(), found.device->context);
      graphite(memory.initWrapping(), found.device->wrapping);
    }
    auto outputs = memory.initOutputs(static_cast<unsigned>(found.outputs.size()));
    for (unsigned index = 0; index < outputs.size(); ++index) {
      const auto &[identifier, display] = found.outputs[index];
      auto entry = outputs[index];
      entry.setOutput(identifier);
      entry.setSwapchain(display.swapchain);
      graphite(entry.initRecorder(), display.recorder);
      entry.setUploads(display.uploads);
      entry.setUploadCount(display.uploadCount);
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled brightness(BrightnessContext context) override {
    screen_.brightness(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled setBrightness(SetBrightnessContext context) override {
    if (!allowed(context, "set the brightness") || screen_.refuseBrightness(context)) {
      co_return;
    }
    auto percent = std::clamp(context.params().getPercent(), 0.0, 100.0);
    screen_.brighten(percent);
    settings_.keep(percent);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled workspaces(WorkspacesContext context) override {
    screen_.workspaces(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled outputs(OutputsContext context) override {
    screen_.outputs(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled pointers(PointersContext context) override {
    screen_.pointers(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled clipboardHistory(ClipboardHistoryContext context) override {
    if (historian(context, "read the clipboard's history")) {
      screen_.clipboardHistory(std::move(context));
    }
    co_return;
  }
  desktop::base::rpc::Handled useClipboardEntry(UseClipboardEntryContext context) override {
    if (!historian(context, "use the clipboard's history")) {
      co_return;
    }
    auto params = context.params();
    if (auto status = co_await screen_.useClipboardEntry(params.getEntry(), params.getPaste());
        status != desktop::SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }
  desktop::base::rpc::Handled insertText(InsertTextContext context) override {
    if (!insert_) {
      desktop::base::logWarning("%s may not insert text into a window: it was not given "
                                "windows:insert.",
                                application_.c_str());
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    auto text = context.params().getText();
    answer(context, screen_.insertText({text.cStr(), text.size()}));
    co_return;
  }
  desktop::base::rpc::Handled pinClipboardEntry(PinClipboardEntryContext context) override {
    if (!historian(context, "pin the clipboard's history")) {
      co_return;
    }
    auto params = context.params();
    if (auto status = co_await screen_.pinClipboardEntry(params.getEntry(), params.getPinned());
        status != desktop::SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }
  desktop::base::rpc::Handled removeClipboardEntry(RemoveClipboardEntryContext context) override {
    if (!historian(context, "change the clipboard's history")) {
      co_return;
    }
    if (auto status = co_await screen_.removeClipboardEntry(context.params().getEntry());
        status != desktop::SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }
  desktop::base::rpc::Handled clearClipboardHistory(ClearClipboardHistoryContext context) override {
    if (!historian(context, "clear the clipboard's history")) {
      co_return;
    }
    screen_.clearClipboardHistory();
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled showWorkspace(ShowWorkspaceContext context) override {
    if (!allowed(context, "change workspaces")) {
      co_return;
    }
    if (!screen_.showWorkspace(position(context.params().getWorkspace()))) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled createWorkspace(CreateWorkspaceContext context) override {
    if (!allowed(context, "change workspaces")) {
      co_return;
    }
    auto name = std::string_view(context.params().getName().cStr());
    if (name.size() > desktop::compositor::Workspaces::kMaximumName) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    auto made = screen_.createWorkspace(name);
    if (made >= screen_.workspaces().count()) {
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }
    screen_.showWorkspace(made);
    context.results().setWorkspace(screen_.workspaces().all()[made].identifier);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled renameWorkspace(RenameWorkspaceContext context) override {
    if (!allowed(context, "change workspaces")) {
      co_return;
    }
    auto found = position(context.params().getWorkspace());
    auto name = std::string_view(context.params().getName().cStr());
    if (found >= screen_.workspaces().count()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    if (!screen_.renameWorkspace(found, name)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled deleteWorkspace(DeleteWorkspaceContext context) override {
    if (!allowed(context, "change workspaces")) {
      co_return;
    }
    auto found = position(context.params().getWorkspace());
    if (found >= screen_.workspaces().count()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    if (!screen_.deleteWorkspace(found)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled placeOutput(PlaceOutputContext context) override {
    if (!displays_ && !desktop_) {
      desktop::base::logWarning("%s may not place the displays: it was not given "
                                "windows:displays.",
                                application_.c_str());
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    auto parameters = context.params();
    if (!screen_.placeOutput(parameters.getOutput(), parameters.getX(), parameters.getY())) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled moveWorkspace(MoveWorkspaceContext context) override {
    if (!allowed(context, "change workspaces")) {
      co_return;
    }
    if (!screen_.moveWorkspace(position(context.params().getWorkspace()),
                               context.params().getOutput())) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled resetWorkspace(ResetWorkspaceContext context) override {
    if (!allowed(context, "change workspaces")) {
      co_return;
    }
    auto found = position(context.params().getWorkspace());
    if (!screen_.resetWorkspace(found)) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled current(CurrentContext context) override {
    if (!allowed(context, "follow the current window")) {
      co_return;
    }
    screen_.current(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled currentMenu(CurrentMenuContext context) override {
    if (!allowed(context, "open the current window's menu")) {
      co_return;
    }
    if (!screen_.currentMenu(context.params().getLeft(), context.params().getWidth())) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled currentCommands(CurrentCommandsContext context) override {
    if (!allowed(context, "read the current window's commands")) {
      co_return;
    }
    screen_.currentCommands(context.results());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled statuses(StatusesContext context) override {
    if (!allowed(context, "follow the windows' statuses")) {
      co_return;
    }
    screen_.statuses(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled asleep(AsleepContext context) override {
    if (!allowed(context, "follow the sleeping windows")) {
      co_return;
    }
    screen_.asleep(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled drawAsleep(DrawAsleepContext context) override {
    if (!allowed(context, "draw a sleeping window")) {
      co_return;
    }
    screen_.reap();
    auto error = desktop::SystemCallError::kSuccess;
    auto channel = screen_.drawAsleep(context.params().getWindow(), error);
    if (!channel.isValid()) {
      context.fail(error);
      co_return;
    }
    context.handles.channel = desktop::base::Channel(channel);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled closeAsleep(CloseAsleepContext context) override {
    if (!allowed(context, "close a sleeping window")) {
      co_return;
    }
    if (!screen_.closeAsleep(context.params().getWindow())) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled programCrashed(ProgramCrashedContext context) override {
    if (!crashes_) {
      desktop::base::logWarning("%s may not say that a program crashed: it was not given "
                                "windows:crashes.",
                                application_.c_str());
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    screen_.reap();
    screen_.programCrashed(context.params().getSession(), context.params().getCrash());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled attend(AttendContext context) override {
    if (!trusted_) {
      desktop::base::logWarning("%s may not wait for a person to be at a window: it was not given "
                                "windows:trusted.",
                                application_.c_str());
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    screen_.reap();
    std::vector<uint64_t> programs;
    for (auto program : context.params().getPrograms()) {
      programs.push_back(program);
    }
    std::string application = context.params().getApplication().cStr();
    auto line = desktop::window::statusText(context.params().getLine().cStr());
    screen_.attend(std::move(context), programs, application, std::move(line));
    co_return;
  }

  desktop::base::rpc::Handled showStatus(ShowStatusContext context) override {
    if (!allowed(context, "answer a window's status")) {
      co_return;
    }
    auto params = context.params();
    auto action = params.getAction();
    auto status = screen_.showStatus(params.getWindow(), params.getSerial(), params.getAnswer(),
                                     std::string_view(action.cStr(), action.size()));
    if (status != desktop::SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled light(LightContext context) override {
    if (!allowed(context, "light the screen")) {
      co_return;
    }
    screen_.light();
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled desktopKeys(DesktopKeysContext context) override {
    if (!allowed(context, "list the desktop's keys")) {
      co_return;
    }
    screen_.desktopKeys(context.results());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled runCommand(RunCommandContext context) override {
    if (!allowed(context, "run the current window's commands")) {
      co_return;
    }
    auto id = context.params().getId();
    auto status =
        screen_.runCommand(context.params().getWindow(), std::string_view(id.cStr(), id.size()));
    if (status != desktop::SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled idle(IdleContext context) override {
    context.results().setMicroseconds(screen_.idleFor());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled lock(LockContext context) override {
    if (!lock_) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    screen_.lockSession();
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled unlock(UnlockContext context) override {
    if (!lock_) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    screen_.unlockSession();
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled holdDisplay(HoldDisplayContext context) override {
    if (!allowed(context, "hold the display")) {
      co_return;
    }
    std::vector<uint64_t> sessions;
    for (auto session : context.params().getSessions()) {
      sessions.push_back(session);
    }
    screen_.holdDisplay(std::move(sessions), context.replyTarget().server);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled displayHolders(DisplayHoldersContext context) override {
    if (!allowed(context, "follow who holds the display")) {
      co_return;
    }
    screen_.displayHolders(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled locked(LockedContext context) override {
    if (!lock_ && !allowed(context, "follow the session's lock")) {
      co_return;
    }
    screen_.locked(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled windows(WindowsContext context) override {
    if (!automating(context, "list the windows")) {
      co_return;
    }
    screen_.listWindows(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled highlight(HighlightContext context) override {
    if (!automating(context, "highlight a window's controls")) {
      co_return;
    }
    auto params = context.params();
    if (!screen_.highlight(params.getWindow(),
                           {static_cast<int32_t>(params.getX()),
                            static_cast<int32_t>(params.getY()), params.getWidth(),
                            params.getHeight()},
                           *context.replyTarget().server)) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled lendWorkspace(LendWorkspaceContext context) override {
    if (automating(context, "keep windows in a workspace of its own")) {
      answer(context, screen_.lendWorkspace(context.params().getName().cStr(), session_,
                                            *context.replyTarget().server));
    }
    co_return;
  }

  desktop::base::rpc::Handled useWindow(UseWindowContext context) override {
    if (automating(context, "use a window's controls")) {
      answer(context,
             screen_.useWindow(context.params().getWindow(), *context.replyTarget().server));
    }
    co_return;
  }

  desktop::base::rpc::Handled setAside(SetAsideContext context) override {
    if (automating(context, "move a window")) {
      auto params = context.params();
      answer(context, screen_.setAside(params.getWindow(), params.getAside(),
                                       *context.replyTarget().server));
    }
    co_return;
  }

  desktop::base::rpc::Handled showWindow(ShowWindowContext context) override {
    if (automating(context, "show a window")) {
      answer(context, screen_.showWindow(context.params().getWindow(), session_));
    }
    co_return;
  }

  desktop::base::rpc::Handled closeWindow(CloseWindowContext context) override {
    if (automating(context, "close a window")) {
      answer(context, screen_.askToClose(context.params().getWindow()));
    }
    co_return;
  }

  desktop::base::rpc::Handled screenshot(ScreenshotContext context) override {
    if (!screenshots_) {
      desktop::base::logWarning("%s may not take screenshots: it was not given "
                                "windows:screenshots.",
                                application_.c_str());
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    screen_.screenshot(std::move(context), payer_);
    co_return;
  }

  desktop::base::rpc::Handled automate(AutomateContext context) override {
    if (!automating(context, "reach a window's controls")) {
      co_return;
    }
    auto error = desktop::SystemCallError::kSuccess;
    auto channel = screen_.automate(context.params().getWindow(), error);
    if (!channel.isValid()) {
      context.fail(error);
      co_return;
    }
    context.handles.automation = desktop::base::Channel(channel);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled adopt(AdoptContext context) override {
    uint64_t peer = 0;
    try {
      peer = context.paramHandles.dialog.take().peerId();
    } catch (const std::exception &) {
    }
    auto error = desktop::SystemCallError::kInvalid;
    auto channel = screen_.adopt(peer, application_, session_, error);
    if (!channel.isValid()) {
      desktop::base::logWarning("%s could not take over a window: %ld.", application_.c_str(),
                                static_cast<long>(error));
      context.fail(error);
      co_return;
    }
    context.handles.window = desktop::base::Channel(channel);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled allowActivation(AllowActivationContext context) override {
    if (!activate_) {
      desktop::base::logWarning("%s may not allow a program to bring its windows forward: it was "
                                "not given windows:activate.",
                                application_.c_str());
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    auto params = context.params();
    auto asker = params.getAsker() ? params.getAsker() : session_;
    if (auto status = screen_.allowActivation(params.getSession(), asker, params.getBehind(),
                                              params.getTab());
        status != desktop::SystemCallError::kSuccess) {
      // Routine: the Open service asks for every program it opens, whoever asked it to.
      desktop::base::logDebug("Program %llu may not come forward: the program that asked for it, "
                              "%llu, is not in use.",
                              static_cast<unsigned long long>(params.getSession()),
                              static_cast<unsigned long long>(asker));
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled addBarItem(AddBarItemContext context) override {
    if (!bar_) {
      desktop::base::logWarning("%s may not put an item on the bar: it was not given windows:bar.",
                                application_.c_str());
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    auto application = screen_.applicationFor(application_, context.params().getEntry().cStr());
    if (!screen_.offerBarItem(std::move(application), session_, interrupt_,
                              context.paramHandles.item.take())) {
      context.fail(desktop::SystemCallError::kOutOfBounds);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled nextBarItem(NextBarItemContext context) override {
    if (!allowed(context, "take the items applications put on the bar")) {
      co_return;
    }
    screen_.nextBarItem(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled setPlayback(SetPlaybackContext context) override {
    using Playback = desktop::compositor::MediaPlayers::Playback;
    std::optional<Playback> playback;
    switch (context.params().getPlayback()) {
    case ::MediaPlayback::NONE:
      playback = Playback::kNone;
      break;
    case ::MediaPlayback::PAUSED:
      playback = Playback::kPaused;
      break;
    case ::MediaPlayback::PLAYING:
      playback = Playback::kPlaying;
      break;
    }
    if (!playback) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    screen_.setPlayback(context.replyTarget().server, session_, *playback);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled mediaKey(MediaKeyContext context) override {
    screen_.mediaKey(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled pausePlayback(PausePlaybackContext context) override {
    if (!mayControlMedia()) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    screen_.pausePlayback();
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled pressRemote(PressRemoteContext context) override {
    if (!mayControlMedia()) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    screen_.pressRemote(context.params().getButton());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled playing(PlayingContext context) override {
    if (!mayControlMedia()) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    screen_.playing(std::move(context));
    co_return;
  }

  // Whether the caller may control what other programs play, logged where it may not.
  bool mayControlMedia() const {
    if (!media_) {
      desktop::base::logWarning("%s may not control what plays: it was not given windows:media.",
                                application_.c_str());
    }
    return media_;
  }

  // Before a caller's server is destroyed. See Screen::forget.
  void forget(const desktop::rpc::Compositor::Server &caller) {
    screen_.forget(caller.transport());
  }

  // As its caller goes, which withdraws what it asks a person and gives back the windows it kept
  // off screen at once.
  void ended() {
    if (ending_) {
      screen_.withdraw(*ending_);
      screen_.endAutomation(*ending_);
    }
  }
  void follow(desktop::rpc::Compositor::Server &caller) {
    ending_ = &caller.transport();
    caller.onEnded([](void *service) { static_cast<CompositorService *>(service)->ended(); }, this);
  }

private:
  // The position of the workspace an identifier names, or the count when none does.
  size_t position(uint32_t identifier) const { return screen_.workspaces().find(identifier); }

  // Whether this connection may do what only the desktop does, failing the call with kAccessDenied
  // and saying what it lacks if not.
  template <typename Context> bool allowed(Context &context, const char *what) {
    if (desktop_) {
      return true;
    }
    desktop::base::logWarning("%s may not %s: it was not given windows:desktop.",
                              application_.c_str(), what);
    context.fail(desktop::SystemCallError::kAccessDenied);
    return false;
  }

  // Replies, or fails the call with why not.
  template <typename Context>
  static void answer(Context &context, desktop::SystemCallError status) {
    if (status == desktop::SystemCallError::kSuccess) {
      context.reply();
    } else {
      context.fail(status);
    }
  }

  // Whether this connection may read and change the clipboard's history, failing the call with
  // kAccessDenied and saying what it lacks if not.
  template <typename Context> bool historian(Context &context, const char *what) {
    if (clipboard_) {
      return true;
    }
    desktop::base::logWarning("%s may not %s: it was not given windows:clipboard.",
                              application_.c_str(), what);
    context.fail(desktop::SystemCallError::kAccessDenied);
    return false;
  }

  // Whether this connection may list the windows and reach their controls, failing the call with
  // kAccessDenied and saying what it lacks if not.
  template <typename Context> bool automating(Context &context, const char *what) {
    if (automate_) {
      return true;
    }
    desktop::base::logWarning("%s may not %s: it was not given windows:automate.",
                              application_.c_str(), what);
    context.fail(desktop::SystemCallError::kAccessDenied);
    return false;
  }

  Screen &screen_;
  DisplaySettings &settings_;

  // The program this connection is for, as the Loader named it, and whether its manifest gave it
  // `windows:desktop`, `windows:trusted`, `windows:automate`, `windows:displays` and
  // `windows:activate`. See Provider.connect.
  std::string application_;
  // The program's session, as the Loader names it to its services, and those of the programs that
  // launched it, nearest first.
  uint64_t session_ = 0;
  std::vector<uint64_t> launchers_;

  // The process the buffers of this connection's windows are charged to, which their dialogs and
  // popups share: the caller's, from Provider.connect. Null for the Loader's own connections, whose
  // buffers the compositor pays for.
  std::shared_ptr<const desktop::base::Process> payer_;
  bool desktop_;
  bool trusted_;
  bool automate_;
  bool displays_;
  bool activate_;

  // `windows:lock`: the lock screen, and locking and unlocking the session.
  bool lock_;

  // `windows:clipboard`: the clipboard's history.
  bool clipboard_ = false;

  // `windows:screenshots`: pictures of what the screen shows.
  bool screenshots_ = false;

  // `windows:bar`: items of the program's own on the desktop's bar.
  bool bar_ = false;

  // `windows:media`: controlling what other programs play, and hearing whether they do.
  bool media_ = false;

  // `windows:interrupt`: statuses that interrupt a person.
  bool interrupt_ = false;

  // `windows:crashes`: saying that a program crashed.
  bool crashes_ = false;

  // `windows:insert`: typing into another program's window.
  bool insert_ = false;
  bool kept_ = false;

  // The server this connection's calls arrive on, for a caller that may ask what waits for a person
  // or keep windows off screen.
  const desktop::base::rpc::Server *ending_ = nullptr;
};

// The bar's brightness (library/bar/README.md): the sun, shown while the display has a backlight
// the compositor sets, which opens a slider. A brightness key announces it, so the bar shows the
// level the key left. See services/windows.md#brightness.
class BrightnessItem : public desktop::bar::Actions {
public:
  BrightnessItem(desktop::base::Executor &executor, Screen &screen, DisplaySettings &settings)
      : screen_(screen), settings_(settings), publisher_(executor, *this) {
    screen_.onBrightened([this] { show(); });
  }

  void connect(desktop::base::Channel client) { publisher_.connect(std::move(client)); }

  // The slider moved, which changes the brightness as Compositor.setBrightness does.
  void setLevel(double percent) override {
    if (screen_.brightness()) {
      screen_.brighten(percent);
      settings_.keep(percent);
    }
  }

  void announce() {
    if (screen_.brightness()) {
      publisher_.announce();
    }
  }

private:
  void show() {
    desktop::bar::State state;
    if (auto percent = screen_.brightness()) {
      auto shown = std::to_string(std::lround(*percent)) + "%";
      state.shown = true;
      state.name = "Brightness";
      state.icon.picture = desktop::bar::Picture::Brightness;
      state.tooltip = "Brightness: " + shown;
      state.popup = desktop::bar::Popup::Level;
      state.level = {"Brightness", *percent, 0, 100, 1, 10, "%", {}};
      state.notice = {static_cast<float>(*percent / 100), shown};
    }
    publisher_.publish(std::move(state));
  }

  Screen &screen_;
  DisplaySettings &settings_;
  desktop::bar::Publisher publisher_;
};

class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, Screen &screen,
                         DisplaySettings &settings, BrightnessItem &brightness)
      : executor_(executor), screen_(screen), settings_(settings), brightness_(brightness) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    reap();
    if (context.params().getService() == "bar.brightness") {
      brightness_.connect(context.paramHandles.client.take());
      context.reply();
      co_return;
    }

    auto parameters = context.params();
    auto scopes = parameters.getScopes();
    auto desktop =
        std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "desktop"; });
    auto trusted =
        std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "trusted"; });
    auto automate =
        std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "automate"; });
    auto displays =
        std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "displays"; });
    auto activate =
        std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "activate"; });
    auto lock =
        std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "lock"; });
    auto clipboard =
        std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "clipboard"; });
    auto screenshots = std::any_of(scopes.begin(), scopes.end(),
                                   [](auto scope) { return scope == "screenshots"; });
    auto bar = std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "bar"; });
    auto media =
        std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "media"; });
    auto interrupt =
        std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "interrupt"; });
    auto crashes =
        std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "crashes"; });
    auto insert =
        std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "insert"; });
    std::vector<uint64_t> launchers;
    for (auto launcher : parameters.getLaunchers()) {
      launchers.push_back(launcher);
    }

    Caller caller;
    caller.service = std::make_unique<CompositorService>(
        screen_, settings_, parameters.getApplication().cStr(), parameters.getSession(),
        context.paramHandles.payer.take(), desktop, trusted, automate, displays, activate, lock,
        std::move(launchers), clipboard, screenshots, bar, media, interrupt, crashes, insert,
        parameters.getKept());
    caller.server = std::make_unique<desktop::rpc::Compositor::Server>(
        executor_, context.paramHandles.client.take(), *caller.service);
    if (trusted || automate) {
      caller.service->follow(*caller.server);
    }
    caller.server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

  // Drops callers that have gone. The calls each left waiting on the screen are dropped first,
  // after which nothing should keep its server from idling; a server goes once it has.
  void reap() {
    std::erase_if(callers_, [](const Caller &caller) {
      if (!caller.server->finished()) {
        return false;
      }
      caller.service->forget(*caller.server);
      return caller.server->idle();
    });
  }

private:
  // Destroyed server first, since it calls into its service.
  struct Caller {
    std::unique_ptr<CompositorService> service;
    std::unique_ptr<desktop::rpc::Compositor::Server> server;
  };

  desktop::base::Executor &executor_;
  Screen &screen_;
  DisplaySettings &settings_;
  BrightnessItem &brightness_;
  std::vector<Caller> callers_;
};

desktop::base::Task openDevices(desktop::base::Executor &executor, desktop::base::Channel &found) {
  auto opened = co_await desktop::base::openService(executor, "devices");
  if (opened.ok()) {
    found = opened.handles.service.take();
  }

  executor.stop();
}

desktop::base::Task attachDevice(desktop::base::Executor &executor,
                                 desktop::rpc::DeviceRegistry::Client &devices, const char *name,
                                 desktop::base::Channel &found) {
  auto request = devices.openRequest();
  request.setName(name);
  auto opened = co_await request.send();
  if (opened.ok()) {
    found = opened.handles.device.take();
  }
  executor.stop();
}

desktop::base::Task probeGpu(desktop::base::Executor &executor) {
  auto *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_VENUS);
  desktop_gpu_capabilities capabilities{};
  auto *context = static_cast<desktop_gpu_context *>(nullptr);
  auto *resource = static_cast<desktop_gpu_resource *>(nullptr);
  auto mappingSucceeded = false;

  if (gpu && !desktop_gpu_get_capabilities(gpu, &capabilities)) {
    context = desktop_gpu_context_create(gpu, "compositor-probe", 1);
  }
  if (context) {
    resource = desktop_gpu_resource_create(context, kGpuMemoryHost3d, kGpuBlobMappable, 0,
                                           capabilities.blob_alignment);
  }
  if (resource) {
    size_t size = 0;
    if (auto *mapping = desktop_gpu_resource_map(resource, nullptr, &size)) {
      __builtin_memset(mapping, 0, size);
      mappingSucceeded = !desktop_gpu_resource_unmap(resource);
    }
  }

  if (mappingSucceeded) {
    desktop::base::logInfo(
        "GPU transport: %s, Venus capset %u, %llu MB aperture; CPU drawing remains active.",
        capabilities.device, capabilities.capset_version,
        static_cast<unsigned long long>(capabilities.aperture_size / (1024 * 1024)));
  } else if (gpu) {
    desktop::base::logWarning("The GPU blob mapping probe failed; using CPU drawing.");
  }

  desktop_gpu_resource_destroy(resource);
  desktop_gpu_context_destroy(context);
  desktop_gpu_close(gpu);
  executor.stop();
  co_return;
}

// The buttons a device holds, let go if it goes while holding them, so that a grab does not outlast
// it and the other kind of device is not left waiting (Seat::pointer).
class HeldButtons {
public:
  void note(uint16_t button, uint8_t action) {
    if (!button || button >= 32) {
      return;
    }
    auto bit = uint32_t{1} << button;
    held_ = action == static_cast<uint8_t>(::ButtonAction::RELEASE) ? held_ & ~bit : held_ | bit;
  }

  void release(Screen &screen) {
    for (uint16_t button = 1; held_ && button < 32; ++button) {
      if (held_ & (uint32_t{1} << button)) {
        screen.pointer(static_cast<uint8_t>(::Motion::NONE), 0, 0, button,
                       static_cast<uint8_t>(::ButtonAction::RELEASE), 0, 0);
      }
    }
    held_ = 0;
  }

private:
  uint32_t held_ = 0;
};

// Follows one pointer and moves the cursor. Its axes are given to the Seat before each batch, since
// the Seat scales absolute positions by the axes of whichever device reported them. It is listed
// for Compositor.pointers while it is read.
desktop::base::Task readPointer(std::string name, desktop::rpc::Pointer::Client &pointer,
                                Screen &screen, const InputSettings &settings) {
  auto described = co_await pointer.describeRequest().send();
  if (!described.ok()) {
    desktop::base::logError("Describing %s failed with %ld.", name.c_str(),
                            static_cast<long>(described.status()));
    co_return;
  }

  auto results = described.results();
  auto kind = results.getKind();
  auto absolute = kind == ::PointerKind::TABLET;
  auto width = results.getWidth();
  auto height = results.getHeight();
  std::string identity = results.getIdentity().cStr();
  std::string product = results.getName().cStr();
  auto range = absolute ? " in " + std::to_string(width) + "x" + std::to_string(height) : "";
  desktop::base::logInfo("%s is %s (%s), %s%s.", name.c_str(), product.c_str(), identity.c_str(),
                         kind == ::PointerKind::POINTING_STICK ? "a pointing stick"
                         : absolute                            ? "absolute"
                                                               : "relative",
                         range.c_str());
  // Removed as the device goes, rather than by a destructor, which could run after the Screen's
  // when the compositor stops.
  auto listed = screen.addPointer({identity, product, kind, results.getWheel()});

  desktop::compositor::PointerMotion motion(
      kind == ::PointerKind::POINTING_STICK
          ? desktop::compositor::stickProfile()
          : desktop::compositor::mouseProfile(results.getCountsPerInch()));
  desktop::compositor::WheelMotion wheel;
  HeldButtons held;

  for (;;) {
    auto request = pointer.readRequest();
    request.setCount(64);

    auto received = co_await request.send();
    if (!received.ok()) {
      desktop::base::logWarning("Reading %s stopped with %ld.", name.c_str(),
                                static_cast<long>(received.status()));
      held.release(screen);
      screen.removePointer(listed);
      co_return;
    }

    screen.touched();
    screen.axes(absolute, width, height);
    auto mouse = settings.mouse(identity);
    const desktop::compositor::MotionSettings chosen = {
        .speed = mouse.speed, .acceleration = mouse.acceleration, .scale = screen.scale() / 120.0};
    // Devices report whole detents and windows receive 120ths of one; see window.capnp.
    auto direction = mouse.naturalScrolling ? -1 : 1;
    for (auto event : received.results().getEvents()) {
      auto x = event.getX();
      auto y = event.getY();
      auto vertical = event.getScrollVertical();
      auto horizontal = event.getScrollHorizontal();

      // Relative capture takes the device's own counts and detents, so a game sees what the mouse
      // did; otherwise speed and acceleration apply to relative motion only, since a position is
      // where the pointer is.
      if (screen.relativePointerCaptured()) {
        motion.reset();
        wheel.reset();
        vertical *= desktop::compositor::kScrollDetent;
        horizontal *= desktop::compositor::kScrollDetent;
      } else {
        if (event.getMotion() == ::Motion::RELATIVE) {
          std::tie(x, y) = motion.move(x, y, event.getTime(), chosen);
        }
        std::tie(vertical, horizontal) =
            wheel.turn(vertical, horizontal, event.getTime(), mouse.wheelAcceleration);
      }

      screen.arrived(event.getTime());
      held.note(static_cast<uint16_t>(event.getButton()), static_cast<uint8_t>(event.getAction()));
      screen.pointer(
          static_cast<uint8_t>(event.getMotion()), x, y, static_cast<uint16_t>(event.getButton()),
          static_cast<uint8_t>(event.getAction()), direction * vertical, direction * horizontal);
    }
    screen.arrived(0);
  }
}

// Routes touchpad pointer input through the Seat and has the workspaces follow swipes.
void applyGesture(const desktop::compositor::GestureOutput &output, Screen &screen) {
  if (output.dx || output.dy || output.scrollVertical || output.scrollHorizontal) {
    auto motion = (output.dx || output.dy) ? ::Motion::RELATIVE : ::Motion::NONE;
    screen.pointer(static_cast<uint8_t>(motion), output.dx, output.dy, 0, 0, output.scrollVertical,
                   output.scrollHorizontal, output.scrollPhase);
  }
  for (auto phase : output.scrollEnds) {
    screen.pointer(static_cast<uint8_t>(::Motion::NONE), 0, 0, 0, 0, 0, 0, phase);
  }
  for (const auto &[button, action] : output.buttons) {
    screen.pointer(static_cast<uint8_t>(::Motion::NONE), 0, 0, button, action, 0, 0);
  }
  screen.swipe(output.swipe, output.swipeTravel, output.swipeSpeed);
}

// How often coasting scrolls, about once a refresh.
constexpr uint64_t kCoastInterval = 16 * 1000;

// Keeps scrolling after a flick until it slows to a stop or a finger lands, which the reader sees
// and which ends the coasting the next time this looks.
desktop::base::Task coast(std::shared_ptr<desktop::compositor::Gestures> gestures,
                          std::shared_ptr<bool> running, desktop::base::Executor &executor,
                          Screen &screen) {
  auto timer = desktop::base::Timer::create();
  while (gestures->coasting()) {
    timer.setAfter(std::chrono::microseconds(kCoastInterval));
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
    auto output = gestures->coast(monotonicNow());
    if (!output.empty()) {
      applyGesture(output, screen);
    }
  }
  *running = false;
}

// Follows one touchpad: Gestures turns its frames into pointer input and workspace swipes.
desktop::base::Task readTouchpad(std::string name, desktop::rpc::Touchpad::Client &touchpad,
                                 desktop::base::Executor &executor, Screen &screen,
                                 const InputSettings &settings) {
  auto described = co_await touchpad.describeRequest().send();
  if (!described.ok()) {
    desktop::base::logError("Describing %s failed with %ld.", name.c_str(),
                            static_cast<long>(described.status()));
    co_return;
  }

  desktop::compositor::TouchSurface surface;
  surface.width = described.results().getWidth();
  surface.height = described.results().getHeight();
  surface.widthMicrometers = described.results().getWidthMicrometers();
  surface.heightMicrometers = described.results().getHeightMicrometers();
  surface.clickpad = described.results().getClickpad();
  desktop::base::logInfo("%s is a touchpad of %ux%u over %ux%u um%s.", name.c_str(), surface.width,
                         surface.height, surface.widthMicrometers, surface.heightMicrometers,
                         surface.clickpad ? ", a clickpad" : "");

  auto current = [&settings, &screen] {
    const auto &chosen = settings.touchpad();
    desktop::compositor::GestureSettings gesture;
    gesture.scale = screen.scale() / 120.0;
    gesture.speed = chosen.speed;
    gesture.acceleration = chosen.acceleration;
    gesture.tapToClick = chosen.tapToClick;
    gesture.tapSensitivity = chosen.tapSensitivity;
    gesture.naturalScrolling = chosen.naturalScrolling;
    return gesture;
  };
  auto gestures = std::make_shared<desktop::compositor::Gestures>(surface, current());
  auto coasting = std::make_shared<bool>(false);
  HeldButtons held;

  for (;;) {
    auto request = touchpad.readRequest();
    request.setCount(64);

    auto received = co_await request.send();
    if (!received.ok()) {
      desktop::base::logWarning("Reading %s stopped with %ld.", name.c_str(),
                                static_cast<long>(received.status()));
      held.release(screen);
      screen.swipe(desktop::compositor::SwipePhase::kCancelled, 0, 0);
      co_return;
    }

    screen.touched();
    gestures->configure(current());
    for (auto frame : received.results().getFrames()) {
      desktop::compositor::TouchFrame touch;
      touch.time = frame.getTime();
      touch.button = frame.getButton();
      for (auto contact : frame.getContacts()) {
        touch.contacts.push_back({.identifier = contact.getIdentifier(),
                                  .x = contact.getX(),
                                  .y = contact.getY(),
                                  .touching = contact.getTouching(),
                                  .finger = contact.getFinger()});
      }

      auto output = gestures->frame(touch);
      if (!output.empty()) {
        screen.arrived(frame.getArrived());
        for (const auto &[button, action] : output.buttons) {
          held.note(button, action);
        }
        applyGesture(output, screen);
      }
    }
    screen.arrived(0);

    if (gestures->coasting() && !*coasting) {
      *coasting = true;
      executor.spawn(coast(gestures, coasting, executor, screen));
    }
  }
}

// Routes a touchscreen's pointer reports through the Seat, each motion onto the area touches land
// on. Motion with nowhere to land is dropped.
void applyTouch(const std::vector<desktop::compositor::TouchPointer> &output,
                const desktop::compositor::TouchscreenSurface &surface, Screen &screen) {
  for (const auto &report : output) {
    auto motion = ::Motion::NONE;
    if (report.moves) {
      auto area = screen.touchArea();
      if (!area.empty()) {
        screen.axes(true, surface.width, surface.height, area);
        motion = ::Motion::ABSOLUTE;
      }
    }
    screen.pointer(static_cast<uint8_t>(motion), report.x, report.y, report.button, report.action,
                   report.scrollVertical, report.scrollHorizontal, report.scrollPhase,
                   desktop::compositor::PointerSource::kTouch);
  }
}

// Presses for a finger held still and scrolls on after a flick, until neither is happening: what
// a touchscreen does between its frames.
desktop::base::Task
followTouches(std::shared_ptr<desktop::compositor::TouchscreenGestures> gestures,
              desktop::compositor::TouchscreenSurface surface, std::shared_ptr<bool> running,
              desktop::base::Executor &executor, Screen &screen) {
  auto timer = desktop::base::Timer::create();
  for (;;) {
    auto deadline = gestures->deadline();
    if (!deadline && !gestures->coasting()) {
      break;
    }
    auto now = monotonicNow();
    auto wait = gestures->coasting() ? kCoastInterval : (deadline > now ? deadline - now : 0);
    timer.setAfter(std::chrono::microseconds(wait));
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
    now = monotonicNow();
    auto output = gestures->coasting() ? gestures->coast(now) : gestures->wait(now);
    if (!output.empty()) {
      applyTouch(output, surface, screen);
    }
  }
  *running = false;
}

// Follows one touchscreen: TouchscreenGestures turns its frames into the pointer input a mouse
// would have made, on the display it covers.
desktop::base::Task readTouchscreen(std::string name,
                                    desktop::rpc::Touchscreen::Client &touchscreen,
                                    desktop::base::Executor &executor, Screen &screen) {
  auto described = co_await touchscreen.describeRequest().send();
  if (!described.ok()) {
    desktop::base::logError("Describing %s failed with %ld.", name.c_str(),
                            static_cast<long>(described.status()));
    co_return;
  }

  desktop::compositor::TouchscreenSurface surface;
  surface.width = described.results().getWidth();
  surface.height = described.results().getHeight();
  surface.widthMicrometers = described.results().getWidthMicrometers();
  surface.heightMicrometers = described.results().getHeightMicrometers();
  desktop::base::logInfo("%s is a touchscreen of %ux%u over %ux%u um, %u contacts.", name.c_str(),
                         surface.width, surface.height, surface.widthMicrometers,
                         surface.heightMicrometers,
                         static_cast<unsigned>(described.results().getContacts()));
  if (!surface.width || !surface.height) {
    desktop::base::logError("%s has no range.", name.c_str());
    co_return;
  }

  auto gestures = std::make_shared<desktop::compositor::TouchscreenGestures>(surface);
  auto following = std::make_shared<bool>(false);

  for (;;) {
    auto request = touchscreen.readRequest();
    request.setCount(64);

    auto received = co_await request.send();
    if (!received.ok()) {
      desktop::base::logWarning("Reading %s stopped with %ld.", name.c_str(),
                                static_cast<long>(received.status()));
      // What it held, it lets go, so the mouse is not kept waiting for it.
      applyTouch(gestures->cancel(), surface, screen);
      co_return;
    }

    // With the display it covers off, as with the lid closed, a touch does nothing, not even light
    // the other displays.
    auto area = screen.touchArea();
    if (area.empty()) {
      applyTouch(gestures->cancel(), surface, screen);
      continue;
    }

    screen.touched();
    auto logical = 120.0 / screen.scale();
    gestures->configure({.logicalPerUnitX = area.width * logical / surface.width,
                         .logicalPerUnitY = area.height * logical / surface.height});
    for (auto frame : received.results().getFrames()) {
      desktop::compositor::TouchscreenFrame touch;
      touch.time = frame.getTime();
      touch.arrived = frame.getArrived();
      for (auto contact : frame.getContacts()) {
        touch.contacts.push_back({.identifier = contact.getIdentifier(),
                                  .x = contact.getX(),
                                  .y = contact.getY(),
                                  .touching = contact.getTouching(),
                                  .finger = contact.getFinger()});
      }

      auto output = gestures->frame(touch);
      if (!output.empty()) {
        screen.arrived(frame.getArrived());
        applyTouch(output, surface, screen);
      }
    }
    screen.arrived(0);

    if ((gestures->deadline() || gestures->coasting()) && !*following) {
      *following = true;
      executor.spawn(followTouches(gestures, surface, following, executor, screen));
    }
  }
}

// Follows one keyboard, whose input goes to the focused window. Every keyboard types into the same
// place: the compositor decides who receives input, not which device it came from.
desktop::base::Task readKeyboard(std::string name, desktop::rpc::Keyboard::Client &keyboard,
                                 Screen &screen) {
  for (;;) {
    auto request = keyboard.readRequest();
    request.setCount(64);

    auto received = co_await request.send();
    if (!received.ok()) {
      desktop::base::logWarning("Reading %s stopped with %ld.", name.c_str(),
                                static_cast<long>(received.status()));
      co_return;
    }

    screen.touched();
    for (auto event : received.results().getEvents()) {
      screen.arrived(event.getTime());
      screen.key(static_cast<uint16_t>(event.getKey()), static_cast<uint8_t>(event.getAction()));
    }
    screen.arrived(0);
  }
}

// Every pointer, touchpad, touchscreen and keyboard, including ones that arrive later: a USB mouse
// plugged in, or a touchpad whose driver is on the system volume and binds after the compositor
// starts.
class InputDevices {
public:
  InputDevices(desktop::base::Executor &executor, desktop::base::Channel devices, Screen &screen,
               const InputSettings &settings)
      : executor_(executor), screen_(screen), settings_(settings),
        transport_(executor, std::move(devices), desktop::rpc::DeviceRegistry::kInterfaceId),
        registry_(transport_) {
    transport_.start();
  }

  void follow() {
    screen_.onCapsLock([this](bool on) {
      for (auto &attached : attached_) {
        if (attached->keyboard) {
          executor_.spawn(light(*attached, on));
        }
      }
    });
    executor_.spawn(followClass("pointer"));
    executor_.spawn(followClass("touchpad"));
    executor_.spawn(followClass("touchscreen"));
    executor_.spawn(followClass("keyboard"));
  }

private:
  // One opened device: its channel's client and the typed client over it, kept for the life of the
  // program.
  struct Attached {
    std::string name;
    std::unique_ptr<desktop::base::rpc::Client> transport;
    std::unique_ptr<desktop::rpc::Pointer::Client> pointer;
    std::unique_ptr<desktop::rpc::Touchpad::Client> touchpad;
    std::unique_ptr<desktop::rpc::Touchscreen::Client> touchscreen;
    std::unique_ptr<desktop::rpc::Keyboard::Client> keyboard;
  };

  // Lights or puts out a keyboard's Caps Lock light. A keyboard gone, or without the light, is no
  // matter; a refusal is logged.
  static desktop::base::Task light(Attached &keyboard, bool on) {
    auto request = keyboard.keyboard->setLightsRequest();
    request.setCapsLock(on);
    auto answered = co_await request.send();
    if (!answered.ok() && (answered.status() != desktop::SystemCallError::kCanceled) &&
        (answered.status() != desktop::SystemCallError::kPeerClosed)) {
      desktop::base::logWarning("%s would not light Caps Lock: %ld.", keyboard.name.c_str(),
                                static_cast<long>(answered.status()));
    }
  }

  desktop::base::Task followClass(std::string deviceClass) {
    uint64_t generation = 0;
    for (;;) {
      auto request = registry_.watchRequest();
      request.setClass(deviceClass.c_str());
      request.setGeneration(generation);
      auto changed = co_await request.send();
      if (!changed.ok()) {
        desktop::base::logError("Watching for %s devices failed with %ld.", deviceClass.c_str(),
                                static_cast<long>(changed.status()));
        co_return;
      }

      generation = changed.results().getGeneration();
      for (auto listed : changed.results().getDevices()) {
        std::string name = listed.cStr();
        if (std::find(seen_.begin(), seen_.end(), name) != seen_.end()) {
          continue;
        }
        seen_.push_back(name);
        co_await attach(name, deviceClass);
      }
    }
  }

  desktop::base::Async<bool> attach(std::string name, std::string deviceClass) {
    auto request = registry_.openRequest();
    request.setName(name.c_str());
    auto opened = co_await request.send();
    if (!opened.ok()) {
      desktop::base::logWarning("Opening %s failed with %ld.", name.c_str(),
                                static_cast<long>(opened.status()));
      co_return false;
    }

    auto attached = std::make_unique<Attached>();
    if (deviceClass == "pointer") {
      attached->transport = std::make_unique<desktop::base::rpc::Client>(
          executor_, opened.handles.device.take(), desktop::rpc::Pointer::kInterfaceId);
      attached->pointer = std::make_unique<desktop::rpc::Pointer::Client>(*attached->transport);
      attached->transport->start();
      executor_.spawn(readPointer(name, *attached->pointer, screen_, settings_));
    } else if (deviceClass == "touchpad") {
      attached->transport = std::make_unique<desktop::base::rpc::Client>(
          executor_, opened.handles.device.take(), desktop::rpc::Touchpad::kInterfaceId);
      attached->touchpad = std::make_unique<desktop::rpc::Touchpad::Client>(*attached->transport);
      attached->transport->start();
      executor_.spawn(readTouchpad(name, *attached->touchpad, executor_, screen_, settings_));
    } else if (deviceClass == "touchscreen") {
      attached->transport = std::make_unique<desktop::base::rpc::Client>(
          executor_, opened.handles.device.take(), desktop::rpc::Touchscreen::kInterfaceId);
      attached->touchscreen =
          std::make_unique<desktop::rpc::Touchscreen::Client>(*attached->transport);
      attached->transport->start();
      executor_.spawn(readTouchscreen(name, *attached->touchscreen, executor_, screen_));
    } else {
      attached->transport = std::make_unique<desktop::base::rpc::Client>(
          executor_, opened.handles.device.take(), desktop::rpc::Keyboard::kInterfaceId);
      attached->keyboard = std::make_unique<desktop::rpc::Keyboard::Client>(*attached->transport);
      attached->transport->start();
      attached->name = name;
      executor_.spawn(readKeyboard(name, *attached->keyboard, screen_));
      // A keyboard plugged in while Caps Lock is on shows it too.
      if (screen_.capsLock()) {
        executor_.spawn(light(*attached, true));
      }
    }

    attached_.push_back(std::move(attached));
    co_return true;
  }

  desktop::base::Executor &executor_;
  Screen &screen_;
  const InputSettings &settings_;
  desktop::base::rpc::Client transport_;
  desktop::rpc::DeviceRegistry::Client registry_;
  std::vector<std::string> seen_;
  std::vector<std::unique_ptr<Attached>> attached_;
};

// Follows firmware brightness and microphone mute keys, the lid, the AC adapter and waking. The lid
// is read initially and after every event, since watch coalesces notifications and a lid change can
// be replaced by another event; the AC adapter initially, after a battery change or waking, and
// after any answer that skipped events. A change during a read is picked up by the next watch.
// `powered` is told whether the machine runs on its battery: only with an adapter that reports
// itself offline, so a machine that cannot tell counts as plugged in. A machine without ACPI never
// starts this.
desktop::base::Task watchFirmware(desktop::rpc::Acpi::Client &firmware, Screen &screen,
                                  std::function<void(bool up)> pressed,
                                  std::function<void()> microphoneMute,
                                  std::function<void(bool onBattery)> powered) {
  uint64_t seen = 0;
  auto adapterChanged = true;
  for (;;) {
    auto lid = co_await firmware.lidRequest().send();
    if (lid.ok() && lid.results().getPresent()) {
      screen.lid(lid.results().getOpen());
    }
    if (adapterChanged) {
      auto adapter = co_await firmware.acAdapterRequest().send();
      if (adapter.ok()) {
        powered(adapter.results().getPresent() && !adapter.results().getOnline());
      }
    }

    auto request = firmware.watchRequest();
    request.setSeen(seen);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      desktop::base::logWarning("Watching the firmware stopped with %ld.",
                                static_cast<long>(answered.status()));
      co_return;
    }
    auto skipped = answered.results().getCount() > seen + 1;
    seen = answered.results().getCount();
    auto event = answered.results().getEvent();
    adapterChanged = skipped || (event == ::Event::BATTERY_CHANGED) || (event == ::Event::RESUMED);
    if ((event == ::Event::BRIGHTNESS_UP) || (event == ::Event::BRIGHTNESS_DOWN)) {
      screen.touched();
      pressed(event == ::Event::BRIGHTNESS_UP);
    } else if (event == ::Event::MICROPHONE_MUTE) {
      screen.touched();
      microphoneMute();
    } else if (event == ::Event::RESUMED) {
      // Waking counts as input, so the power button that woke the machine lights the screen, and
      // the screen's countdown starts again.
      screen.touched();
    }
    // Skipped events may have held a waking.
    if (skipped || (event == ::Event::RESUMED)) {
      screen.woke();
    }
  }
}

// Follows what the display shows, which another program can change: see Screen::showing. Stops
// quietly on an output that does not offer Output.showing.
desktop::base::Task watchShowing(desktop::rpc::Output::Client &display, Screen &screen) {
  uint32_t generation = 0;
  for (;;) {
    auto request = display.showingRequest();
    request.setSince(generation);
    auto changed = co_await request.send();
    if (!changed.ok()) {
      if (changed.status() != desktop::SystemCallError::kNoCall) {
        desktop::base::logError("Watching what the display shows failed with %ld.",
                                static_cast<long>(changed.status()));
      }
      co_return;
    }

    generation = changed.results().getGeneration();
    screen.showing(changed.results().getFramebuffer(), changed.results().getFlushedHere());
  }
}

// Follows the display's mode. A long-pending call rather than a poll: the request carries the
// generation the screen is laid out for, and the reply arrives when the device moves to another.
//
// A display whose driver ended leaves nothing to show the desktop on, and the device the Device
// Manager binds again is a new one this process does not have. The Compositor is essential, so
// ending here restarts the machine. See library/loader.md#when-a-service-ends.
desktop::base::Task watchDisplay(desktop::base::rpc::Client &transport,
                                 desktop::rpc::Output::Client &display, Screen &screen,
                                 uint32_t generation) {
  for (;;) {
    auto request = display.watchRequest();
    request.setSince(generation);

    auto changed = co_await request.send();
    if (!changed.ok()) {
      if (desktop::base::connectionLost(transport)) {
        desktop::base::logError("The display's driver ended, and the desktop cannot be shown "
                                "without it.");
        desktop::base::processExit(1);
      }

      desktop::base::logError("Watching the display failed with %ld.",
                              static_cast<long>(changed.status()));
      co_return;
    }

    auto width = changed.results().getWidth();
    auto height = changed.results().getHeight();
    generation = changed.results().getGeneration();

    // Put out, as when its display is taken away: its workspaces go to another output in use once
    // it has been dark a while, and otherwise the screen keeps its size until it is lit again.
    if (!screen.firstModeChanged(width, height, changed.results().getStride())) {
      co_return;
    }
    if (width && height) {
      desktop::base::logInfo("The screen is %ux%u at a scale of %u/120.", width, height,
                             screen.scale());
      screen.wake();
    }
  }
}

// Lights `identifier` at `mode`, converting with the transform `convert` fills, if given one.
// False, with the reason logged, if the display refuses.
desktop::base::Async<bool> lightOutput(desktop::rpc::Display::Client &engine, uint32_t identifier,
                                       const desktop::compositor::DisplayMode &mode,
                                       std::function<void(::ColorTransform::Builder)> convert) {
  auto request = engine.configureRequest();
  auto setting = request.initOutputs(1)[0];
  setting.setIdentifier(identifier);
  setting.setLit(true);
  auto wanted = setting.initMode();
  wanted.setWidth(mode.width);
  wanted.setHeight(mode.height);
  wanted.setRefreshMillihertz(mode.refreshMillihertz);
  wanted.setMinimumRefreshMillihertz(mode.minimumRefreshMillihertz);
  wanted.setHdr(mode.hdr);
  if (convert) {
    convert(setting.initTransform());
  }
  auto configured = co_await request.send();
  if (configured.status() == desktop::SystemCallError::kNoCall) {
    // A driver that cannot light this output, or not at this mode, as the AMD driver cannot light
    // a DisplayPort display or a mode its hub cannot fetch beside the panel's.
    desktop::base::logInfo("Output %u's driver cannot light it.", identifier);
    co_return false;
  }
  if (!configured.ok()) {
    desktop::base::logError("Lighting output %u at %ux%u failed with %ld.", identifier, mode.width,
                            mode.height, static_cast<long>(configured.status()));
    co_return false;
  }
  if (mode.minimumRefreshMillihertz) {
    desktop::base::logInfo("Lit output %u at %ux%u, %u.%03u Hz, variable down to %u.%03u Hz.",
                           identifier, mode.width, mode.height, mode.refreshMillihertz / 1000,
                           mode.refreshMillihertz % 1000, mode.minimumRefreshMillihertz / 1000,
                           mode.minimumRefreshMillihertz % 1000);
  } else {
    desktop::base::logInfo("Lit output %u at %ux%u, %u.%03u Hz.", identifier, mode.width,
                           mode.height, mode.refreshMillihertz / 1000,
                           mode.refreshMillihertz % 1000);
  }
  co_return true;
}

// The modes an output's display offers, preferred first, as Display.outputs lists them.
std::vector<desktop::compositor::DisplayMode> modesOf(::OutputInfo::Reader described) {
  std::vector<desktop::compositor::DisplayMode> modes;
  for (auto mode : described.getModes()) {
    modes.push_back({mode.getWidth(), mode.getHeight(), mode.getRefreshMillihertz(),
                     mode.getSubsampled(), mode.getMinimumRefreshMillihertz(), mode.getHdr()});
  }
  return modes;
}

// Chooses the first output to compose onto and opens it: the first lit, or else the first with a
// display connected, which is lit at the mode `chosenFor` names for its display, or else its
// preferred mode, or else the first, without HDR, which it is lit in once the outputs are followed.
// The others are followOutputs'; see the start of services/windows.md.
desktop::base::Task openOutput(
    desktop::base::Executor &executor, desktop::rpc::Display::Client &engine,
    std::function<std::optional<desktop::compositor::ChosenMode>(::OutputInfo::Reader)> chosenFor,
    uint32_t &chosen, std::string &connector, desktop::base::Channel &found) {
  auto request = engine.outputsRequest();
  request.setSince(0);
  auto listed = co_await request.send();
  if (!listed.ok()) {
    desktop::base::logError("Listing the display's outputs failed with %ld.",
                            static_cast<long>(listed.status()));
    executor.stop();
    co_return;
  }

  auto outputs = listed.results().getOutputs();
  std::optional<unsigned> lit;
  std::optional<unsigned> connected;
  for (unsigned index = 0; index < outputs.size(); ++index) {
    if (!lit && outputs[index].getLit()) {
      lit = index;
    }
    if (!connected && outputs[index].getConnected() && outputs[index].getModes().size()) {
      connected = index;
    }
  }
  if (outputs.size()) {
    auto index = lit ? *lit : (connected ? *connected : 0);
    chosen = outputs[index].getIdentifier();
    connector = outputs[index].getConnector().cStr();
    if (!lit && connected) {
      auto offered = modesOf(outputs[index]);
      auto mode = desktop::compositor::lightingFor(offered, chosenFor(outputs[index]), true, false);
      (void)co_await lightOutput(engine, chosen, mode.value());
    }
    auto opening = engine.outputRequest();
    opening.setIdentifier(chosen);
    auto opened = co_await opening.send();
    if (opened.ok()) {
      found = opened.handles.output.take();
    }
  }
  executor.stop();
}

} // namespace

// The identity Workspaces knows a display by: its EDID's manufacturer, product and serial number,
// and the connector's name where the EDID gives no serial number or there is none, so two displays
// of one model are told apart by where they are plugged in.
std::string identityOf(::OutputInfo::Reader described) {
  auto bytes = described.getEdid();
  auto edid = desktop::display::parseEdid(std::span(bytes.begin(), bytes.size()));
  std::string identity = edid ? edid->identity() : std::string();
  if (!edid || !edid->hasSerial()) {
    identity += "@";
    identity += described.getConnector().cStr();
  }
  return identity;
}

// The name a display's EDID gives it, or empty.
std::string nameOf(::OutputInfo::Reader described) {
  auto bytes = described.getEdid();
  auto edid = desktop::display::parseEdid(std::span(bytes.begin(), bytes.size()));
  return edid ? edid->name : std::string();
}

// What a display's EDID says of its colors, where it gave an EDID that parses.
std::optional<desktop::display::EdidColor> edidColorOf(::OutputInfo::Reader described) {
  auto bytes = described.getEdid();
  auto edid = desktop::display::parseEdid(std::span(bytes.begin(), bytes.size()));
  return edid ? std::optional(edid->color) : std::nullopt;
}

// The picture's size a display's EDID gives, in millimeters, zero where it gives none, and for a
// window on a host, whose EDID describes no display: QEMU makes its size up from its pixels, at 100
// to the inch.
std::pair<uint32_t, uint32_t> sizeOf(::OutputInfo::Reader described) {
  if (described.getEmulated()) {
    return {0, 0};
  }
  auto bytes = described.getEdid();
  auto edid = desktop::display::parseEdid(std::span(bytes.begin(), bytes.size()));
  return edid ? std::pair(edid->widthMillimeters, edid->heightMillimeters) : std::pair(0u, 0u);
}

// Where a display's camera is in the mode it is lit at, or empty where it has none or that mode is
// too small to have it.
Rectangle cameraOf(::OutputInfo::Reader described) {
  auto camera = described.getCamera();
  auto lit = described.getMode();
  if ((uint64_t{camera.getX()} + camera.getWidth() > lit.getWidth()) ||
      (camera.getHeight() >= lit.getHeight())) {
    return {};
  }
  return {static_cast<int32_t>(camera.getX()), 0, camera.getWidth(), camera.getHeight()};
}

void Screen::followOutputs(desktop::rpc::Display::Client &engine) {
  engine_ = &engine;
  executor_.spawn(follow(engine));
  if (gpuUnopened_) {
    executor_.spawn(findFailedGpu(engine));
  }
}

// A display that goes away puts its output out (see Display.outputs), so an output with a display
// connected and not lit has just been plugged in, or the compositor has just started: it is lit at
// the mode chosen for its display, or else its preferred mode, and the generation that follows
// reports it lit. A lit output not at the mode chosen for its display is lit again at it.
desktop::base::Task Screen::follow(desktop::rpc::Display::Client &engine) {
  uint32_t generation = 0;
  for (;;) {
    auto request = engine.outputsRequest();
    request.setSince(generation);
    auto listed = co_await request.send();
    if (!listed.ok()) {
      // An ended driver is watchDisplay's to report.
      co_return;
    }
    generation = listed.results().getGeneration();
    auto listing = listed.results().getOutputs();
    for (auto described : listing) {
      auto identifier = described.getIdentifier();
      if (!described.getConnected()) {
        // Plugged in again, its display may be lit in HDR after all.
        if (auto *known = outputFor(identifier)) {
          hdrRefused_.erase(known->identity);
        }
        continue;
      }
      if (!described.getModes().size()) {
        continue;
      }
      auto offered = modesOf(described);
      DisplayFacts display{identityOf(described), edidColorOf(described), described.getEmulated()};
      if (!described.getLit()) {
        (void)co_await light(identifier, display, wantedMode(display.identity, offered).value());
        continue;
      }
      auto lit = described.getMode();
      desktop::compositor::DisplayMode mode{lit.getWidth(),
                                            lit.getHeight(),
                                            lit.getRefreshMillihertz(),
                                            lit.getSubsampled(),
                                            lit.getMinimumRefreshMillihertz(),
                                            lit.getHdr()};
      if (auto *known = outputFor(identifier)) {
        // Another display on a lit output is another set of displays.
        known->connector = described.getConnector().cStr();
        known->name = nameOf(described);
        std::tie(known->widthMillimeters, known->heightMillimeters) = sizeOf(described);
        known->edidColor = display.edidColor;
        known->emulated = display.emulated;
        known->camera = cameraOf(described);
        known->colorTransform = described.getColorTransform();
        known->modes = std::move(offered);
        known->mode = mode;
        known->pacing.setRefresh(mode.refreshMillihertz, mode.minimumRefreshMillihertz != 0);
        if (!known->relighting) {
          known->hdr = mode.hdr ? std::optional(hdrFor(display)) : std::nullopt;
        }
        composeWindows(*known);
        auto builtIn = std::exchange(known->builtIn, described.getBuiltIn());
        if (display.identity != known->identity || builtIn != known->builtIn) {
          known->identity = display.identity;
          followLid();
          arrange();
          wake();
          if (known == &out()) {
            probeBacklight();
          }
        }
        applyScale(*known, scaleFor(*known));
        applyColor(*known, colorFor(display));
        noticeOutputs();
        // Lit at another mode than the one chosen for its display, as the first output is when
        // its display was lit before the compositor started; tried once until the choice changes.
        if (auto wanted = wantedMode(known->identity, known->modes);
            wanted && (*wanted != mode) && (known->refused != wanted)) {
          if (!co_await light(identifier, display, *wanted)) {
            if (auto *still = outputFor(identifier)) {
              still->refused = wanted;
            }
          }
        }
        continue;
      }
      outputs_.push_back(std::make_unique<Output>());
      auto &output = *outputs_.back();
      output.identifier = identifier;
      output.identity = display.identity;
      output.connector = described.getConnector().cStr();
      output.name = nameOf(described);
      output.builtIn = described.getBuiltIn();
      std::tie(output.widthMillimeters, output.heightMillimeters) = sizeOf(described);
      output.edidColor = display.edidColor;
      output.emulated = display.emulated;
      output.camera = cameraOf(described);
      output.colorTransform = described.getColorTransform();
      output.modes = std::move(offered);
      output.mode = mode;
      output.pacing.setRefresh(mode.refreshMillihertz, mode.minimumRefreshMillihertz != 0);
      output.scale = scaleFor(output);
      output.color = colorFor(display);
      output.hdr = mode.hdr ? std::optional(hdrFor(display)) : std::nullopt;
      desktop::base::logInfo("Output %u (%s) shows %s.", identifier,
                             described.getConnector().cStr(),
                             desktop::display::color::describe(output.color).c_str());
      if (!co_await open(output, engine)) {
        desktop::base::logError("Output %u (%s) is lit but cannot be composed onto.", identifier,
                                described.getConnector().cStr());
      } else if (auto *opened = outputFor(identifier)) {
        sendColor(*opened);
      }
    }
  }
}

desktop::base::Async<bool> Screen::open(Output &output, desktop::rpc::Display::Client &engine) {
  auto request = engine.outputRequest();
  request.setIdentifier(output.identifier);
  auto opened = co_await request.send();
  if (!opened.ok()) {
    desktop::base::logError("Opening output %u failed with %ld.", output.identifier,
                            static_cast<long>(opened.status()));
    co_return false;
  }
  output.transport = std::make_unique<desktop::base::rpc::Client>(
      executor_, opened.handles.output.take(), desktop::rpc::Output::kInterfaceId);
  output.client = std::make_unique<desktop::rpc::Output::Client>(*output.transport);
  output.transport->start();
  output.display = output.client.get();

  auto mode = co_await output.display->modeRequest().send();
  auto frame = co_await output.display->frameRequest().send();
  if (!mode.ok() || !frame.ok()) {
    desktop::base::logError("Output %u gave no mode or framebuffer (%ld, %ld).", output.identifier,
                            static_cast<long>(mode.status()), static_cast<long>(frame.status()));
    co_return false;
  }
  if (!map(output, frame.handles.pages.release())) {
    co_return false;
  }
  output.generation = mode.results().getGeneration();
  executor_.spawn(watchMode(output));
  executor_.spawn(watchShowing(output));
  auto width = mode.results().getWidth();
  auto height = mode.results().getHeight();
  // Active before it is resized, which arranges the active outputs.
  output.active = width && height;
  output.active = output.active && resize(output, width, height, mode.results().getStride());
  if (output.active) {
    desktop::base::logInfo("Composing output %u, %ux%u.", output.identifier, width, height);
    followLid();
  }
  co_return true;
}

// An output besides the first going dark stops being composed onto, and is composed onto again at
// its new mode once lit.
desktop::base::Task Screen::watchMode(Output &output) {
  for (;;) {
    auto request = output.display->watchRequest();
    request.setSince(output.generation);
    auto changed = co_await request.send();
    if (!changed.ok()) {
      co_return;
    }
    output.generation = changed.results().getGeneration();
    modeChanged(output, changed.results().getWidth(), changed.results().getHeight(),
                changed.results().getStride());
  }
}

bool Screen::modeChanged(Output &output, uint32_t width, uint32_t height, uint32_t stride) {
  auto was = output.active;
  // Its swapchain goes with it, and another is made once it is lit again.
  if (!(width && height) && onGpu(output)) {
    stopGpu(output, "its display went dark", Leaving::kDark);
  }
  // Put out, the output is no longer blanked (Output.blank); the first output's dark is the
  // screen's, which setBlank asks for again once it is lit.
  if (!(width && height) && (&output != &out())) {
    output.blanked = false;
    output.dark = false;
    output.blankWhenShown = false;
  }
  if (was && !(width && height)) {
    // Before arranging hides its windows and so takes focus from them.
    const auto *shown = workspaces_.shownOn(keyOf(output));
    output.heldFocus = shown && shown->holds(seat_.focus());
    output.darkSince = monotonicNow();
    executor_.spawn(holdDark(output));
  }
  output.active = width && height;
  if (output.active) {
    output.darkSince = 0;
  }
  auto resized = output.active && resize(output, width, height, stride);
  output.active = resized;
  if (output.active != was) {
    desktop::base::logInfo("Output %u is %s.", output.identifier,
                           output.active ? "lit again" : "dark");
    // A dark output's workspaces go to the primary; with the lid closed, whether another display
    // is in use decides where the built-in display's go.
    followLid();
    arrangeOutputs();
    arrange();
    wake();
    // Lit unblanked, it blanks again while the screen is blank, as every display in use does.
    if (output.active && (idle_.blank() || out().dark)) {
      executor_.spawn(setBlank());
    }
  }
  return resized || !(width && height);
}

desktop::base::Task Screen::holdDark(Output &output) {
  try {
    if (!output.holdTimer.valid()) {
      output.holdTimer = desktop::base::Timer::create();
    }
    output.holdTimer.set(
        desktop::base::Deadline(std::chrono::microseconds(output.darkSince + kDarkHold)));
    (void)co_await desktop::base::Awaitable(executor_, output.holdTimer.handle());
  } catch (const std::exception &thrown) {
    desktop::base::logWarning("Could not wait for output %u to stay dark (%s).", output.identifier,
                              thrown.what());
    output.darkSince = 0;
  }
  arrange();
  wake();
}

desktop::base::Task Screen::watchShowing(Output &output) {
  uint32_t generation = 0;
  for (;;) {
    auto request = output.display->showingRequest();
    request.setSince(generation);
    auto changed = co_await request.send();
    if (!changed.ok()) {
      co_return;
    }
    generation = changed.results().getGeneration();
    showing(output, changed.results().getFramebuffer(), changed.results().getFlushedHere());
  }
}

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  if (!desktop::base::bootstrapChannel().isValid()) {
    desktop::base::logWarning("No bootstrap channel; cannot reach the display.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::base::Channel devices;
  executor.spawn(openDevices(executor, devices));
  executor.run();

  if (!devices.valid()) {
    desktop::base::logError("Could not reach the device registry.");
    return 1;
  }

  desktop::base::Channel device;
  desktop::base::Channel firmwareDevice;

  {
    desktop::base::rpc::Client transport(executor, std::move(devices),
                                         desktop::rpc::DeviceRegistry::kInterfaceId);
    desktop::rpc::DeviceRegistry::Client registry(transport);
    transport.start();
    executor.spawn(attachDevice(executor, registry, "display/0", device));
    executor.run();
    executor.spawn(attachDevice(executor, registry, "firmware/0", firmwareDevice));
    executor.run();

    // Back for InputDevices below.
    devices = transport.take();
  }

  if (!device.valid()) {
    desktop::base::logError("No display to compose onto.");
    return 1;
  }

  // Both kept for the life of the program: the display engine, which lights the output again when
  // its display comes back, and the output, since every frame flushes through it.
  desktop::base::rpc::Client engineTransport(executor, std::move(device),
                                             desktop::rpc::Display::kInterfaceId);
  desktop::rpc::Display::Client engine(engineTransport);
  engineTransport.start();

  DisplaySettings displaySettings;
  uint32_t outputIdentifier = 0;
  std::string outputConnector;
  desktop::base::Channel outputChannel;
  auto chosenFor = [&displaySettings](::OutputInfo::Reader described) {
    return displaySettings.displayMode(identityOf(described));
  };
  executor.spawn(
      openOutput(executor, engine, chosenFor, outputIdentifier, outputConnector, outputChannel));
  executor.run();
  if (!outputChannel.valid()) {
    desktop::base::logError("The display has no output to compose onto.");
    return 1;
  }

  desktop::base::rpc::Client displayTransport(executor, std::move(outputChannel),
                                              desktop::rpc::Output::kInterfaceId);
  desktop::rpc::Output::Client display(displayTransport);
  displayTransport.start();

  desktop::ui::AppearanceSettings appearanceSettings;
  desktop::base::Worker files(executor, "files");
  Screen screen(executor, files, displaySettings.scale(), appearanceSettings.current());
  if (!screen.attach(display, outputIdentifier, outputConnector)) {
    return 1;
  }
  screen.serve(display);
  screen.chooseBackend();

  executor.spawn(probeGpu(executor));
  executor.run();

  desktop::base::logInfo("%s is composing a %ux%u logical screen at a scale of %u/120.", argv[0],
                         screen.layout().width(), screen.layout().height(), screen.scale());

  BrightnessItem brightnessItem(executor, screen, displaySettings);
  ProviderImplementation answering(executor, screen, displaySettings, brightnessItem);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  screen.restoreWindows(restoresWindows);
  screen.keepWorkspaces();
  screen.keepPinnedCopies();
  screen.followApplications();

  executor.spawn(watchDisplay(displayTransport, display, screen, screen.generation()));
  executor.spawn(watchShowing(display, screen));
  screen.followOutputs(engine);

  // Counted from startup, as if the boot were input. Plugged in until the firmware says otherwise,
  // which a machine without ACPI never does.
  IdleSettings idleSettings;
  auto onBattery = false;
  auto applied = std::numeric_limits<uint64_t>::max();
  auto retime = [&screen, &idleSettings, &onBattery, &applied] {
    auto timeout = idleSettings.blankAfter(onBattery);
    auto locked = idleSettings.blankLockedAfter();
    if (timeout != applied) {
      applied = timeout;
      if (timeout) {
        desktop::base::logInfo("The screen goes dark after %llu s without input.",
                               static_cast<unsigned long long>(timeout / 1000000));
      } else {
        desktop::base::logInfo("The screen does not go dark without input.");
      }
    }
    screen.blankAfter(timeout, locked);
  };
  retime();
  idleSettings.follow(executor, retime);
  if (auto brightness = displaySettings.brightness()) {
    screen.brighten(*brightness);
  }
  screen.probeBacklight();

  // A scale, mode or brightness saved while this runs is applied immediately.
  screen.chooseDisplays(
      [&displaySettings](const std::string &identity) {
        return displaySettings.displayScale(identity);
      },
      [&displaySettings](const std::string &identity) {
        return displaySettings.displayMode(identity);
      },
      [&displaySettings](const std::string &identity) {
        return displaySettings.displayVariableRefresh(identity);
      },
      [&displaySettings](const std::string &identity) {
        return displaySettings.displayColor(identity);
      },
      [&displaySettings](const std::string &identity) {
        return displaySettings.displayHdr(identity);
      });
  displaySettings.follow(
      executor, files,
      [&screen](uint32_t scale) {
        if (screen.rescale(scale)) {
          desktop::base::logInfo("The system scale is %u/120.", scale);
          screen.wake();
        }
      },
      [&screen] {
        screen.redisplay();
        screen.wake();
      },
      [&screen](double percent) { screen.brighten(percent); },
      [&screen, &displaySettings] { screen.nightLight(displaySettings.night()); });

  // The night light, which follows its settings and the time zone's sunset.
  ZoneSettings zoneSettings;
  screen.timeZone(zoneSettings.zone());
  zoneSettings.follow(executor, [&screen, &zoneSettings] { screen.timeZone(zoneSettings.zone()); });
  screen.nightLight(displaySettings.night());

  // Likewise an appearance saved while this runs.
  appearanceSettings.follow(executor, [&screen, &appearanceSettings] {
    if (screen.restyle(appearanceSettings.current())) {
      screen.wake();
    }
  });

  // None is required: a screen with nothing to type at is still a screen, and devices that arrive
  // later are followed as they do.
  InputSettings inputSettings;
  inputSettings.follow(executor);

  // Whether copies are kept beyond the one the clipboard holds, as the person chose.
  ClipboardSettings clipboardSettings;
  screen.keepClipboardHistory(clipboardSettings.history());
  clipboardSettings.follow(executor, [&screen, &clipboardSettings] {
    screen.keepClipboardHistory(clipboardSettings.history());
  });

  // Which programs given it may interrupt, as the person chose.
  InterruptSettings interruptSettings;
  screen.allowInterrupts([&interruptSettings](const std::string &application) {
    return interruptSettings.allows(application);
  });
  interruptSettings.follow(executor, [&screen] { screen.interruptsChanged(); });
  InputDevices input(executor, std::move(devices), screen, inputSettings);
  input.follow();

  // Brightness keys, from the keyboard or, on some laptops, the firmware, step the brightness.
  // See services/windows.md.
  // Each announces the level, at a limit too, so the bar shows what the key did.
  auto stepBrightness = [&screen, &displaySettings, &brightnessItem](bool up) {
    auto current = screen.brightness();
    if (!current) {
      return;
    }
    auto next = desktop::compositor::steppedBrightness(*current, up);
    if (next != *current) {
      screen.brighten(next);
      displaySettings.keep(next);
    }
    brightnessItem.announce();
  };
  screen.onBrightnessKey(stepBrightness);
  SoundKeys soundKeys(executor);
  screen.onSoundKey([&soundKeys](SoundKey key) { soundKeys.press(key); });
  std::unique_ptr<desktop::base::rpc::Client> firmwareTransport;
  std::unique_ptr<desktop::rpc::Acpi::Client> firmwareClient;
  if (firmwareDevice.valid()) {
    firmwareTransport = std::make_unique<desktop::base::rpc::Client>(
        executor, std::move(firmwareDevice), desktop::rpc::Acpi::kInterfaceId);
    firmwareClient = std::make_unique<desktop::rpc::Acpi::Client>(*firmwareTransport);
    firmwareTransport->start();
    executor.spawn(watchFirmware(
        *firmwareClient, screen, stepBrightness,
        [&soundKeys] { soundKeys.press(SoundKey::kMicrophoneMute); },
        [&onBattery, &retime, &screen](bool battery) {
          if (battery != onBattery) {
            onBattery = battery;
            desktop::base::logInfo("Running on %s.", battery ? "battery" : "mains power");
            retime();
            screen.powered(battery);
          }
        }));
  }

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
