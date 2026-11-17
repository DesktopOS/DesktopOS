/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Displays page
 *   Desktop Settings
 **********************************************************/
#include "displays.h"

#include <algorithm>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <chrono>
#include <cstdio>
#include <service_registry.rpc.h>
#include <settings/path.h>
#include <settings/registry.h>
#include <string>
#include <ui/host.h>
#include <utility>
#include <window.rpc.h>

namespace desktop::settings {
namespace {

// How wide a section of the page grows, as the Privacy page's do.
constexpr float kWidest = 640;

// How long a scale given waits for the compositor to follow the setting, in steps of a tenth of
// a second, before the page shows the displays as they are.
constexpr int kScaleWaits = 10;

std::string describe(SystemCallError status) {
  return "error " + std::to_string(static_cast<long>(status)) + ".";
}

// A scale in 120ths as the page names it, such as "150%".
std::string percent(uint32_t scale) { return std::to_string((scale * 100 + 60) / 120) + "%"; }

// Whether `display` is the one whose scale is system.display.scale: the built-in display, or the
// first output where none is built in.
bool systemScaled(const std::vector<ShownDisplay> &displays, const ShownDisplay &display) {
  auto builtIn = std::ranges::any_of(displays, &ShownDisplay::builtIn);
  if (builtIn) {
    return display.builtIn;
  }
  auto first = std::ranges::min_element(displays, {}, &ShownDisplay::identifier);
  return first != displays.end() && first->identifier == display.identifier;
}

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

Form::Page DisplaysPage::page() {
  return {.name = "displays",
          .heading = "Display Arrangement",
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
        perform({identifier, x, y, {}, 0});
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
            perform({std::nullopt, 0, 0, identity, scale});
          }
        }
      };
      auto caption = label(key + "-scale-label", "Scale");
      caption.width = fixed(64);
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

bool DisplaysPage::writeScale(const ShownDisplay &display, uint32_t scale, std::string &why) {
  Diagnostic error;
  auto store = domain::open({}, "system.display", error);
  auto value = Value(static_cast<double>(scale) / 120.0);
  auto key = systemScaled(displays_, display) ? std::string("scale")
                                              : path::join({"monitors", display.identity, "scale"});
  if (!store || !store->set(key, std::move(value), error)) {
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
  std::optional<uint32_t> waitingFor;
  if (request.scaled) {
    auto found = std::ranges::find(displays_, *request.scaled, &ShownDisplay::identity);
    std::string why;
    if (found == displays_.end()) {
      status_ = "That display is no longer connected.";
    } else if (!writeScale(*found, request.scale, why)) {
      status_ = "Could not save the scale: " + why;
    } else {
      status_ = found->title() + " is drawn at " + percent(request.scale) + ".";
      waitingFor = request.scale;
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
    auto followed = !waitingFor || std::ranges::any_of(displays_, [&](const ShownDisplay &each) {
      return each.identity == *request.scaled && each.scale == *waitingFor;
    });
    if (followed || wait >= kScaleWaits) {
      break;
    }
    timer.setAfter(std::chrono::milliseconds(100));
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  for (const auto &display : displays_) {
    auto shown = percent(display.scale);
    if (auto found = chosen_.find(display.identity); found != chosen_.end()) {
      found->second.set(shown);
    }
  }
  transport.stop();
  busy_ = false;
  co_return true;
}
} // namespace desktop::settings
