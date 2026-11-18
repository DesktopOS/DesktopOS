/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Display page
 *   Desktop Settings
 **********************************************************/
#include "displays.h"

#include <algorithm>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <service_registry.rpc.h>
#include <settings/path.h>
#include <settings/registry.h>
#include <string>
#include <ui/host.h>
#include <utility>
#include <window.rpc.h>

namespace desktop::settings {
namespace {

// How wide a section of the page grows, as the Privacy page's do, and the captions of each
// display's drop-downs, so they line up.
constexpr float kWidest = 640;
constexpr float kCaptionWidth = 80;

// How long a scale or mode given waits for the compositor to follow the setting, in steps of a
// tenth of a second, before the page shows the displays as they are. A mode lights the display
// again, which takes longer.
constexpr int kScaleWaits = 10;
constexpr int kModeWaits = 50;

std::string describe(SystemCallError status) {
  return "error " + std::to_string(static_cast<long>(status)) + ".";
}

// A scale in 120ths as the page names it, such as "150%".
std::string percent(uint32_t scale) { return std::to_string((scale * 100 + 60) / 120) + "%"; }

// The displays the compositor reports, in use first, each group in the order it lists them.
base::Async<std::optional<std::vector<ShownDisplay>>>
readDisplays(rpc::Compositor::Client &client) {
  auto request = client.outputsRequest();
  request.setSince(0);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return std::nullopt;
  }
  std::vector<ShownDisplay> displays;
  for (auto output : answer.results().getOutputs()) {
    ShownDisplay display;
    display.identifier = output.getIdentifier();
    display.connector = output.getConnector().cStr();
    display.identity = output.getIdentity().cStr();
    display.name = output.getName().cStr();
    display.builtIn = output.getBuiltIn();
    display.inUse = output.getInUse();
    display.x = static_cast<int32_t>(output.getX());
    display.y = static_cast<int32_t>(output.getY());
    display.width = output.getWidth();
    display.height = output.getHeight();
    display.scale = output.getScale();
    display.pixelWidth = output.getPixelWidth();
    display.pixelHeight = output.getPixelHeight();
    display.refreshMillihertz = output.getRefreshMillihertz();
    for (auto mode : output.getModes()) {
      display.modes.push_back(
          {mode.getWidth(), mode.getHeight(), mode.getRefreshMillihertz(), mode.getSubsampled()});
    }
    displays.push_back(std::move(display));
  }
  std::ranges::stable_partition(displays, &ShownDisplay::inUse);
  co_return displays;
}
} // namespace

const std::vector<std::pair<uint32_t, std::string>> &DisplaysPage::scales() {
  static const std::vector<std::pair<uint32_t, std::string>> offered = [] {
    std::vector<std::pair<uint32_t, std::string>> scales;
    for (uint32_t scale : {120u, 150u, 180u, 210u, 240u, 300u, 360u, 480u}) {
      scales.emplace_back(scale, percent(scale));
    }
    return scales;
  }();
  return offered;
}

ShownMode DisplaysPage::shownMode(const ShownDisplay &display) {
  ShownMode current{display.pixelWidth, display.pixelHeight, display.refreshMillihertz};
  for (const auto &mode : display.modes) {
    if ((mode.width == current.width) && (mode.height == current.height) &&
        (mode.refreshMillihertz == current.refreshMillihertz)) {
      return mode;
    }
  }
  return current;
}

std::string DisplaysPage::modeName(const ShownMode &mode) {
  // Hundredths of a hertz, without the zeros after the point.
  auto hundredths = (mode.refreshMillihertz + 5) / 10;
  auto rate = std::to_string(hundredths / 100);
  if (auto fraction = hundredths % 100) {
    rate += '.';
    rate += static_cast<char>('0' + fraction / 10);
    if (fraction % 10) {
      rate += static_cast<char>('0' + fraction % 10);
    }
  }
  return std::to_string(mode.width) + " × " + std::to_string(mode.height) + ", " + rate + " Hz" +
         (mode.subsampled ? " (subsampled color)" : "");
}

Form::Page DisplaysPage::page() {
  return {.name = "displays",
          .heading = "Display",
          .replaces = "system.display",
          .view = [this] { return view(); },
          .shown = [this] { perform({}); },
          .status = [this] { return status_; }};
}

std::vector<ui::Element> DisplaysPage::view() {
  using namespace ui;
  std::vector<Element> sections;
  std::vector<ShownDisplay> inUse;
  for (const auto &display : displays_) {
    if (display.inUse) {
      inUse.push_back(display);
    }
  }

  std::vector<Element> top;
  top.push_back(paragraph(
      "displays-introduction",
      "Drag a display to where it sits beside the others: the pointer crosses from one to the "
      "next where they meet. Each set of displays is remembered as you arrange it, and comes back "
      "that way when you connect the same displays again."));
  if (!loaded_) {
    top.push_back(label("displays-reading", "Reading the displays…", LabelStyle::Secondary));
  } else if (inUse.empty()) {
    top.push_back(label("displays-none", "No display is in use.", LabelStyle::Secondary));
  } else {
    auto placed = [token = lifetime_.token(), this](uint32_t identifier, int32_t x, int32_t y) {
      auto alive = token.lock();
      if (alive && *alive) {
        perform({.place = identifier, .x = x, .y = y});
      }
    };
    top.push_back(arrangement("displays-arrangement", inUse, placed));
  }
  sections.push_back(column("displays-arranged", std::move(top)));

  std::vector<std::string> names;
  for (const auto &[scale, name] : scales()) {
    names.push_back(name);
  }
  for (size_t index = 0; index < displays_.size(); ++index) {
    const auto &display = displays_[index];
    auto key = "display-" + std::to_string(display.identifier);
    std::vector<Element> parts;
    auto heading =
        display.inUse ? std::to_string(index + 1) + "  " + display.title() : display.title();
    parts.push_back(label(key + "-name", heading, LabelStyle::Heading));
    std::string about = display.connector;
    if (display.builtIn) {
      about += ", built in";
    }
    if (display.inUse) {
      about = std::to_string(display.pixelWidth) + " × " + std::to_string(display.pixelHeight) +
              " pixels on " + about;
    } else {
      about += ", not in use";
    }
    parts.push_back(label(key + "-about", about, LabelStyle::Secondary));
    if (display.inUse && !display.modes.empty()) {
      auto current = shownMode(display);
      auto &chosenMode = chosenMode_.try_emplace(display.identity, modeName(current)).first->second;
      std::vector<std::string> modes;
      for (const auto &mode : display.modes) {
        auto name = modeName(mode);
        if (std::ranges::find(modes, name) == modes.end()) {
          modes.push_back(std::move(name));
        }
      }
      if (std::ranges::find(modes, chosenMode.get()) == modes.end()) {
        modes.push_back(chosenMode.get());
      }
      auto changed = [token = lifetime_.token(), this, identity = display.identity,
                      offered = display.modes] {
        auto alive = token.lock();
        auto found = chosenMode_.find(identity);
        if (!alive || !*alive || found == chosenMode_.end()) {
          return;
        }
        for (const auto &mode : offered) {
          if (modeName(mode) == found->second.get()) {
            perform({.moded = identity, .mode = mode});
            return;
          }
        }
      };
      auto caption = label(key + "-mode-label", "Resolution");
      caption.width = fixed(kCaptionWidth);
      parts.push_back(
          row(key + "-moding",
              {std::move(caption), comboBox(key + "-mode", std::move(modes), chosenMode.bind(),
                                            {lifetime_.token(), changed})}));
    }
    if (display.inUse && display.builtIn) {
      auto changed = [token = lifetime_.token(), this] {
        auto alive = token.lock();
        if (alive && *alive) {
          writeBrightness();
        }
      };
      auto caption = label(key + "-brightness-label", "Brightness");
      caption.width = fixed(kCaptionWidth);
      parts.push_back(
          row(key + "-brightening",
              {std::move(caption), slider(key + "-brightness", "Brightness", brightness_.bind(), 0,
                                          100, 1, 10, {lifetime_.token(), changed})}));
    }
    if (display.inUse) {
      auto &chosen = chosen_.try_emplace(display.identity, percent(display.scale)).first->second;
      // A scale between the presets is shown as it is.
      auto choices = names;
      if (std::ranges::find(choices, chosen.get()) == choices.end()) {
        choices.push_back(chosen.get());
      }
      auto changed = [token = lifetime_.token(), this, identity = display.identity] {
        auto alive = token.lock();
        auto found = chosen_.find(identity);
        if (!alive || !*alive || found == chosen_.end()) {
          return;
        }
        for (const auto &[scale, name] : scales()) {
          if (name == found->second.get()) {
            perform({.scaled = identity, .scale = scale});
          }
        }
      };
      auto caption = label(key + "-scale-label", "Scale");
      caption.width = fixed(kCaptionWidth);
      parts.push_back(
          row(key + "-scaling",
              {std::move(caption), comboBox(key + "-scale", std::move(choices), chosen.bind(),
                                            {lifetime_.token(), changed})}));
    }
    sections.push_back(column(key, std::move(parts)));
  }
  for (auto &section : sections) {
    section.width = fill().atMost(kWidest);
  }
  return sections;
}

void DisplaysPage::perform(Request request) {
  if (!host_ || busy_) {
    return;
  }
  busy_ = true;
  host_->perform([this, request = std::move(request)] { return run(request); });
}

// As the compositor's bar slider does, each step as it is made: the compositor follows the saved
// brightness.
void DisplaysPage::writeBrightness() {
  auto percent = std::round(brightness_.get());
  if (percent == written_) {
    return;
  }
  Diagnostic error;
  auto store = domain::open({}, "system.display", error);
  if (!store || !store->set("brightness", Value(static_cast<double>(percent)), error) ||
      !store->save(error)) {
    status_ = "Could not save the brightness: " + error.format();
    return;
  }
  written_ = percent;
}

bool DisplaysPage::writeDisplay(const ShownDisplay &display, std::string_view key, Value value,
                                std::string &why) {
  Diagnostic error;
  auto store = domain::open({}, "system.display", error);
  // Set in the store, then written to the user's file, which is what the compositor follows.
  if (!store ||
      !store->set(path::join({"displays", display.identity, std::string(key)}), std::move(value),
                  error) ||
      !store->save(error)) {
    why = error.format();
    return false;
  }
  return true;
}

base::Async<bool> DisplaysPage::run(Request request) {
  auto opened = co_await base::openService(executor_, "windows");
  if (!opened.ok()) {
    status_ = "Could not reach the compositor: " + describe(opened.status());
    busy_ = false;
    co_return true;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(),
                              rpc::Compositor::kInterfaceId);
  rpc::Compositor::Client compositor(transport);
  transport.start();

  if (request.place) {
    auto place = compositor.placeOutputRequest();
    place.setOutput(*request.place);
    place.setX(request.x);
    place.setY(request.y);
    auto placed = co_await place.send();
    status_ = placed.ok() ? std::string("Placed. The pointer crosses where the displays meet.")
                          : "Could not place the display: " + describe(placed.status());
  }

  // The compositor follows the setting on its own, so the displays are read again until it has.
  std::function<bool(const ShownDisplay &)> followed;
  auto waits = kScaleWaits;
  if (request.scaled) {
    auto found = std::ranges::find(displays_, *request.scaled, &ShownDisplay::identity);
    std::string why;
    if (found == displays_.end()) {
      status_ = "That display is no longer connected.";
    } else if (!writeDisplay(*found, "scale", Value(static_cast<double>(request.scale) / 120.0),
                             why)) {
      status_ = "Could not save the scale: " + why;
    } else {
      status_ = found->title() + " is drawn at " + percent(request.scale) + ".";
      followed = [identity = *request.scaled, scale = request.scale](const ShownDisplay &each) {
        return each.identity == identity && each.scale == scale;
      };
    }
  }
  if (request.moded) {
    auto found = std::ranges::find(displays_, *request.moded, &ShownDisplay::identity);
    const auto &mode = request.mode;
    Value::Object chosen;
    chosen.emplace_back("width", Value(static_cast<int64_t>(mode.width)));
    chosen.emplace_back("height", Value(static_cast<int64_t>(mode.height)));
    chosen.emplace_back("refresh", Value(static_cast<double>(mode.refreshMillihertz) / 1000.0));
    std::string why;
    if (found == displays_.end()) {
      status_ = "That display is no longer connected.";
    } else if (!writeDisplay(*found, "mode", Value(std::move(chosen)), why)) {
      status_ = "Could not save the resolution: " + why;
    } else {
      status_ = found->title() + " shows " + modeName(mode) + ".";
      waits = kModeWaits;
      followed = [identity = *request.moded, mode](const ShownDisplay &each) {
        return each.identity == identity && each.pixelWidth == mode.width &&
               each.pixelHeight == mode.height && each.refreshMillihertz == mode.refreshMillihertz;
      };
    }
  }

  // The brightness as saved, which the compositor's bar or keys may have changed.
  {
    Diagnostic error;
    auto store = domain::open({}, "system.display", error);
    const auto *saved = store ? store->get("brightness") : nullptr;
    if (saved && saved->isNumber()) {
      written_ = std::round(saved->asNumber());
      brightness_.set(static_cast<float>(written_));
    }
  }

  auto timer = base::Timer::create();
  for (int wait = 0;; ++wait) {
    auto read = co_await readDisplays(compositor);
    if (!read) {
      status_ = "Could not read the displays.";
      break;
    }
    displays_ = std::move(*read);
    loaded_ = true;
    if (!followed || std::ranges::any_of(displays_, followed) || wait >= waits) {
      break;
    }
    timer.setAfter(std::chrono::milliseconds(100));
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  for (const auto &display : displays_) {
    if (auto found = chosen_.find(display.identity); found != chosen_.end()) {
      found->second.set(percent(display.scale));
    }
    if (auto found = chosenMode_.find(display.identity); found != chosenMode_.end()) {
      found->second.set(modeName(shownMode(display)));
    }
  }
  transport.stop();
  busy_ = false;
  co_return true;
}
} // namespace desktop::settings
