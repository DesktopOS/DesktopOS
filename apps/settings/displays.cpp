/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Display page
 *   Desktop Settings
 **********************************************************/
#include "displays.h"
#include <settings/pages.h>

#include <algorithm>
#include <base/layers.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <dirent.h>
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
// display's drop-downs at least, so they line up while their text fits, as it does at the default
// font.
constexpr float kWidest = 640;
constexpr float kCaptionWidth = 96;

// How long a scale or mode given waits for the compositor to follow the setting, in steps of a
// tenth of a second, before the page shows the displays as they are. A mode lights the display
// again, which takes longer.
constexpr int kScaleWaits = 10;
constexpr int kModeWaits = 50;

// The least and most light ordinary white has in HDR, in cd/m² (system.display.displays' hdrWhite).
constexpr float kDimmestWhite = 80;
constexpr float kBrightestWhite = 480;

std::string describe(SystemCallError status) {
  return "error " + std::to_string(static_cast<long>(status)) + ".";
}

// A scale in 120ths as the page names it, such as "150%".
std::string percent(uint32_t scale) { return std::to_string((scale * 100 + 60) / 120) + "%"; }

// A refresh rate as the page names it, such as "59.95 Hz": hundredths of a hertz, without the zeros
// after the point.
std::string hertz(uint32_t millihertz) {
  auto hundredths = (millihertz + 5) / 10;
  auto rate = std::to_string(hundredths / 100);
  if (auto fraction = hundredths % 100) {
    rate += '.';
    rate += static_cast<char>('0' + fraction / 10);
    if (fraction % 10) {
      rate += static_cast<char>('0' + fraction % 10);
    }
  }
  return rate + " Hz";
}

// The color choices the page names, before the profiles: the setting's "automatic" first.
constexpr const char *kAutomatic = "Automatic";
constexpr const char *kStandardSpaces[] = {"sRGB", "Display P3", "Adobe RGB"};

// What the compositor takes a display to show, as the page says it.
std::string shownColor(::DisplayColor::Reader color) {
  switch (color.getSource()) {
  case ::DisplayColor::Source::NOTHING:
    return "sRGB, assumed";
  case ::DisplayColor::Source::EMULATED:
    return "sRGB (virtual display)";
  case ::DisplayColor::Source::CHOSEN:
    switch (color.getSpace()) {
    case ::ColorPrimaries::DISPLAY_P3:
      return "Display P3";
    case ::ColorPrimaries::ADOBE_RGB:
      return "Adobe RGB";
    default:
      return "sRGB";
    }
  case ::DisplayColor::Source::EDID_SRGB:
  case ::DisplayColor::Source::EDID_NEAR_SRGB:
    return "sRGB, per its EDID";
  case ::DisplayColor::Source::EDID_UNUSABLE:
    return "sRGB; its EDID's colors are unusable";
  case ::DisplayColor::Source::EDID:
    return "its EDID's colors";
  case ::DisplayColor::Source::PROFILE:
    return "its ICC profile";
  }
  return "sRGB";
}

// The night light's schedules as system.display.nightLight names them and as the page does.
constexpr std::pair<const char *, const char *> kNightWhen[] = {
    {"off", "Off"}, {"sunset", "Sunset to sunrise"}, {"hours", "Between these times"}};

// The times the night light's drop-downs offer: every half hour.
const std::vector<std::string> &halfHours() {
  static const std::vector<std::string> times = [] {
    std::vector<std::string> made;
    for (int minutes = 0; minutes < 24 * 60; minutes += 30) {
      char text[8];
      snprintf(text, sizeof(text), "%02d:%02d", minutes / 60, minutes % 60);
      made.emplace_back(text);
    }
    return made;
  }();
  return times;
}

// The ICC profiles in /User/Color and /Desktop/Color, by name, each once.
std::vector<std::string> findProfiles() {
  std::vector<std::string> names;
  for (const auto &root : base::kLayers) {
    auto directory = std::string(root.path) + "/Color";
    auto *listing = opendir(directory.c_str());
    if (!listing) {
      continue;
    }
    while (auto *entry = readdir(listing)) {
      std::string name = entry->d_name;
      auto lower = name;
      for (auto &character : lower) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
      }
      if ((lower.ends_with(".icc") || lower.ends_with(".icm")) &&
          (std::ranges::find(names, name) == names.end())) {
        names.push_back(std::move(name));
      }
    }
    closedir(listing);
  }
  std::ranges::sort(names);
  return names;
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
    display.refreshMillihertz = output.getRefreshMillihertz();
    display.slowestRefreshMillihertz = output.getSlowestRefreshMillihertz();
    display.variableRefresh = output.getVariableRefresh();
    display.colorShown = shownColor(output.getColor());
    display.srgbCoverage = output.getColor().getSrgbCoverage();
    display.displayP3Coverage = output.getColor().getDisplayP3Coverage();
    display.widthMillimeters = output.getWidthMillimeters();
    display.heightMillimeters = output.getHeightMillimeters();
    for (auto scale : output.getScales()) {
      display.scales.push_back(scale);
    }
    for (auto mode : output.getModes()) {
      display.modes.push_back({mode.getWidth(), mode.getHeight(), mode.getRefreshMillihertz(),
                               mode.getSubsampled(), mode.getHdr()});
    }
    display.hdrOffered = output.getHdr().getOffered();
    display.hdrOn = output.getHdr().getOn();
    display.hdrWhite = output.getHdr().getWhite();
    display.hdrPeak = output.getHdr().getPeak();
    displays.push_back(std::move(display));
  }
  std::ranges::stable_partition(displays, &ShownDisplay::inUse);
  co_return displays;
}
} // namespace

std::string DisplaysPage::scaleName(const ShownDisplay &display, uint32_t scale) {
  auto name = percent(scale);
  if (!scale || !display.pixelWidth || !display.pixelHeight || !display.widthMillimeters ||
      !display.heightMillimeters) {
    return name;
  }
  auto pixels = std::hypot(double(display.pixelWidth), double(display.pixelHeight));
  auto inches =
      std::hypot(double(display.widthMillimeters), double(display.heightMillimeters)) / 25.4;
  auto units = pixels / inches * 120.0 / static_cast<double>(scale);
  return name + " (" + std::to_string(std::lround(units)) + " ppi)";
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
  return std::to_string(mode.width) + " × " + std::to_string(mode.height) + ", " +
         hertz(mode.refreshMillihertz) + (mode.subsampled ? " (subsampled color)" : "");
}

Form::Page DisplaysPage::page() {
  return {.name = std::string(pages::kDisplays.name),
          .heading = std::string(pages::kDisplays.heading),
          .replaces = std::string(pages::kDisplays.replaces),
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
    auto arranged = arrangement("displays-arrangement", inUse, placed);
    arranged.tooltip = "Drag the displays to match how they are arranged.";
    top.push_back(std::move(arranged));
  }
  sections.push_back(column("displays-arranged", std::move(top)));

  for (size_t index = 0; index < displays_.size(); ++index) {
    const auto &display = displays_[index];
    auto key = "display-" + std::to_string(display.identifier);
    std::vector<Element> parts;
    auto heading =
        display.inUse ? std::to_string(index + 1) + "  " + display.title() : display.title();
    parts.push_back(label(key + "-name", heading, LabelStyle::Heading));
    // Its connector; the resolution drop-down below says its mode.
    std::string about = display.connector;
    if (display.builtIn) {
      about += ", built in";
    }
    if (!display.inUse) {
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
      caption.width = content().atLeast(kCaptionWidth);
      parts.push_back(
          row(key + "-moding",
              {std::move(caption), comboBox(key + "-mode", std::move(modes), chosenMode.bind(),
                                            {lifetime_.token(), changed})}));
    }
    if (display.slowestRefreshMillihertz) {
      parts.push_back(variableView(display, key));
    }
    if (display.inUse && display.builtIn) {
      auto changed = [token = lifetime_.token(), this] {
        auto alive = token.lock();
        if (alive && *alive) {
          writeBrightness();
        }
      };
      auto caption = label(key + "-brightness-label", "Brightness");
      caption.width = content().atLeast(kCaptionWidth);
      parts.push_back(
          row(key + "-brightening",
              {std::move(caption), slider(key + "-brightness", "Brightness", brightness_.bind(), 0,
                                          100, 1, 10, {lifetime_.token(), changed})}));
    }
    if (display.inUse) {
      auto &chosen =
          chosen_.try_emplace(display.identity, scaleName(display, display.scale)).first->second;
      // The scales offered it, and one that is not, as one saved at another mode or written by
      // hand, as it is.
      std::vector<std::pair<uint32_t, std::string>> offered;
      std::vector<std::string> choices;
      for (auto scale : display.scales) {
        offered.emplace_back(scale, scaleName(display, scale));
        choices.push_back(offered.back().second);
      }
      if (std::ranges::find(choices, chosen.get()) == choices.end()) {
        choices.push_back(chosen.get());
      }
      auto changed = [token = lifetime_.token(), this, identity = display.identity,
                      offered = std::move(offered)] {
        auto alive = token.lock();
        auto found = chosen_.find(identity);
        if (!alive || !*alive || found == chosen_.end()) {
          return;
        }
        for (const auto &[scale, name] : offered) {
          if (name == found->second.get()) {
            perform({.scaled = identity, .scale = scale});
          }
        }
      };
      auto caption = label(key + "-scale-label", "Scale");
      caption.width = content().atLeast(kCaptionWidth);
      auto scaling =
          comboBox(key + "-scale", std::move(choices), chosen.bind(), {lifetime_.token(), changed});
      scaling.tooltip = "Only scales that divide the resolution evenly are listed. A lower ppi "
                        "makes everything larger.";
      parts.push_back(row(key + "-scaling", {std::move(caption), std::move(scaling)}));
    }
    if (display.inUse) {
      for (auto &part : hdrView(display, key)) {
        parts.push_back(std::move(part));
      }
    }
    // A display lit in HDR is sent colors in a standard of its own, whatever it is taken to show.
    if (display.inUse && !display.litInHdr()) {
      auto shown = display.colorChosen.empty() || (display.colorChosen == "automatic")
                       ? std::string(kAutomatic)
                       : display.colorChosen;
      auto &chosenColor = chosenColor_.try_emplace(display.identity, shown).first->second;
      std::vector<std::string> colors = {kAutomatic};
      colors.insert(colors.end(), std::begin(kStandardSpaces), std::end(kStandardSpaces));
      colors.insert(colors.end(), profiles_.begin(), profiles_.end());
      if (std::ranges::find(colors, chosenColor.get()) == colors.end()) {
        colors.push_back(chosenColor.get());
      }
      auto changed = [token = lifetime_.token(), this, identity = display.identity] {
        auto alive = token.lock();
        auto found = chosenColor_.find(identity);
        if (alive && *alive && found != chosenColor_.end()) {
          auto choice = found->second.get();
          perform({.colored = identity, .color = choice == kAutomatic ? "automatic" : choice});
        }
      };
      auto caption = label(key + "-color-label", "Color");
      caption.width = content().atLeast(kCaptionWidth);
      parts.push_back(
          row(key + "-coloring",
              {std::move(caption), comboBox(key + "-color", std::move(colors), chosenColor.bind(),
                                            {lifetime_.token(), changed})}));
      auto coverage = [](uint16_t thousandths) {
        return std::to_string((thousandths + 5) / 10) + "%";
      };
      parts.push_back(label(key + "-color-about",
                            "Using " + display.colorShown + ": covers " +
                                coverage(display.srgbCoverage) + " of sRGB and " +
                                coverage(display.displayP3Coverage) + " of Display P3.",
                            LabelStyle::Secondary));
    }
    sections.push_back(column(key, std::move(parts)));
  }
  sections.push_back(nightView());
  for (auto &section : sections) {
    section.width = fill().atMost(kWidest);
  }
  return sections;
}

ui::Element DisplaysPage::variableView(const ShownDisplay &display, const std::string &key) {
  auto &on = variable_.try_emplace(display.identity, display.variableRefresh).first->second;
  auto switched = [token = lifetime_.token(), this, identity = display.identity] {
    auto alive = token.lock();
    auto found = variable_.find(identity);
    if (alive && *alive && found != variable_.end()) {
      perform({.varied = identity, .variable = found->second.get()});
    }
  };
  auto box =
      ui::checkbox(key + "-variable", "Variable refresh", on.bind(), {lifetime_.token(), switched});
  box.tooltip = "Slows to " + hertz(display.slowestRefreshMillihertz) +
                " while nothing changes. Some displays flicker.";
  return box;
}

std::vector<ui::Element> DisplaysPage::hdrView(const ShownDisplay &display,
                                               const std::string &key) {
  using namespace ui;
  std::vector<Element> parts;
  if (!display.hdrOffered && !std::ranges::any_of(display.modes, &ShownMode::hdr)) {
    return parts;
  }
  auto &on = hdr_.try_emplace(display.identity, display.hdrOn).first->second;
  auto switched = [token = lifetime_.token(), this, identity = display.identity] {
    auto alive = token.lock();
    auto found = hdr_.find(identity);
    if (alive && *alive && found != hdr_.end()) {
      perform({.ranged = identity, .hdr = found->second.get()});
    }
  };
  auto box = checkbox(key + "-hdr", "HDR", on.bind(), {lifetime_.token(), switched});
  if (!display.hdrOffered) {
    box.enabled = false;
    box.tooltip = "Not available at this resolution.";
  } else if (display.hdrWhite <= 0) {
    box.tooltip = "HDR uses the backlight's range above the set brightness.";
  }
  parts.push_back(std::move(box));
  if (!display.litInHdr()) {
    return parts;
  }

  auto &white = white_.try_emplace(display.identity, display.hdrWhite).first->second;
  auto changed = [token = lifetime_.token(), this, identity = display.identity] {
    auto alive = token.lock();
    if (alive && *alive) {
      writeWhite(identity);
    }
  };
  auto caption = label(key + "-white-label", "SDR brightness");
  caption.width = content().atLeast(kCaptionWidth);
  auto brightest = std::clamp(display.hdrPeak, kDimmestWhite + 1, kBrightestWhite);
  auto sliding = slider(key + "-white", "SDR brightness", white.bind(), kDimmestWhite, brightest, 1,
                        20, {lifetime_.token(), changed});
  sliding.tooltip = "Brightness of everything that is not HDR.";
  auto readout = label(key + "-white-value",
                       std::to_string(static_cast<int>(std::lround(white.get()))) + " cd/m²");
  readout.width = content().atLeast(64);
  parts.push_back(
      row(key + "-whitening", {std::move(caption), std::move(sliding), std::move(readout)}));
  return parts;
}

ui::Element DisplaysPage::nightView() {
  using namespace ui;
  std::vector<Element> parts;
  parts.push_back(label("night-name", "Night light", LabelStyle::Heading));
  auto written = [token = lifetime_.token(), this] {
    auto alive = token.lock();
    if (alive && *alive) {
      writeNight();
    }
  };
  std::vector<std::string> whens;
  for (const auto &[name, title] : kNightWhen) {
    whens.emplace_back(title);
  }
  auto caption = label("night-when-label", "When");
  caption.width = content().atLeast(kCaptionWidth);
  parts.push_back(row("night-when-row", {std::move(caption),
                                         comboBox("night-when", std::move(whens), nightWhen_.bind(),
                                                  {lifetime_.token(), written})}));
  if (nightWhen_.get() == kNightWhen[2].second) {
    auto times = [&](const ui::State<std::string> &state) {
      auto offered = halfHours();
      if (std::ranges::find(offered, state.get()) == offered.end()) {
        offered.push_back(state.get());
      }
      return offered;
    };
    auto from = label("night-from-label", "From");
    from.width = content().atLeast(kCaptionWidth);
    auto until = label("night-to-label", "until");
    parts.push_back(row(
        "night-times",
        {std::move(from),
         comboBox("night-from", times(nightFrom_), nightFrom_.bind(), {lifetime_.token(), written}),
         std::move(until),
         comboBox("night-to", times(nightTo_), nightTo_.bind(), {lifetime_.token(), written})}));
  }
  auto warmth = label("night-warmth-label", "Warmth");
  warmth.width = content().atLeast(kCaptionWidth);
  auto warming = slider("night-warmth", "Warmth", nightWarmth_.bind(), 1900, 6500, 100, 500,
                        {lifetime_.token(), written});
  warming.tooltip = "Lower is warmer; 6500 K changes nothing.";
  // A readout as wide as the form's sliders have.
  auto kelvin = label("night-warmth-value",
                      std::to_string(static_cast<int>(std::lround(nightWarmth_.get()))) + " K");
  kelvin.width = content().atLeast(64);
  parts.push_back(row("night-warming", {std::move(warmth), std::move(warming), std::move(kelvin)}));
  return column("night", std::move(parts));
}

void DisplaysPage::readNight() {
  Diagnostic error;
  auto store = domain::open({}, "system.display", error);
  if (!store) {
    return;
  }
  if (const auto *when = store->get("nightLight"); when && when->isString()) {
    for (const auto &[name, title] : kNightWhen) {
      if (when->asString() == name) {
        nightWhen_.set(title);
      }
    }
  }
  for (auto [key, state] : {std::pair{"nightFrom", &nightFrom_}, std::pair{"nightTo", &nightTo_}}) {
    if (const auto *time = store->get(key); time && time->isString()) {
      state->set(std::string(time->asString()));
    }
  }
  if (const auto *kelvin = store->get("nightTemperature"); kelvin && kelvin->isNumber()) {
    nightWarmth_.set(static_cast<float>(kelvin->asNumber()));
  }
}

// As the brightness is, at each change: the compositor follows the saved settings.
void DisplaysPage::writeNight() {
  Diagnostic error;
  auto store = domain::open({}, "system.display", error);
  std::string when = "off";
  for (const auto &[name, title] : kNightWhen) {
    if (nightWhen_.get() == title) {
      when = name;
    }
  }
  auto kelvin = static_cast<int64_t>(std::lround(nightWarmth_.get() / 100) * 100);
  if (!store || !store->set("nightLight", Value(when), error) ||
      !store->set("nightFrom", Value(nightFrom_.get()), error) ||
      !store->set("nightTo", Value(nightTo_.get()), error) ||
      !store->set("nightTemperature", Value(kelvin), error) || !store->save(error)) {
    status_ = "Could not save the night light: " + error.format();
  }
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

// As the brightness is, at each change.
void DisplaysPage::writeWhite(const std::string &identity) {
  auto display = std::ranges::find(displays_, identity, &ShownDisplay::identity);
  auto white = white_.find(identity);
  if (display == displays_.end() || white == white_.end()) {
    return;
  }
  auto light = std::round(white->second.get());
  if (light == std::round(display->hdrWhite)) {
    return;
  }
  std::string why;
  if (!writeDisplay(*display, "hdrWhite", Value(static_cast<int64_t>(light)), why)) {
    status_ = "Could not save the brightness: " + why;
    return;
  }
  display->hdrWhite = light;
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
    status_ = placed.ok() ? std::string("Moved the display.")
                          : "Could not move the display: " + describe(placed.status());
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
      status_ = "Set " + found->title() + " to " + percent(request.scale) + ".";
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
      status_ = "Set " + found->title() + " to " + modeName(mode) + ".";
      waits = kModeWaits;
      followed = [identity = *request.moded, mode](const ShownDisplay &each) {
        return each.identity == identity && each.pixelWidth == mode.width &&
               each.pixelHeight == mode.height && each.refreshMillihertz == mode.refreshMillihertz;
      };
    }
  }

  if (request.colored) {
    auto found = std::ranges::find(displays_, *request.colored, &ShownDisplay::identity);
    std::string why;
    if (found == displays_.end()) {
      status_ = "That display is no longer connected.";
    } else if (!writeDisplay(*found, "color", Value(request.color), why)) {
      status_ = "Could not save the color: " + why;
    } else {
      status_ = "Set " + found->title() + "'s color to " +
                (request.color == "automatic" ? kAutomatic : request.color) + ".";
      followed = [identity = *request.colored,
                  before = found->colorShown](const ShownDisplay &each) {
        return each.identity == identity && each.colorShown != before;
      };
    }
  }

  if (request.ranged) {
    auto found = std::ranges::find(displays_, *request.ranged, &ShownDisplay::identity);
    std::string why;
    if (found == displays_.end()) {
      status_ = "That display is no longer connected.";
    } else if (!writeDisplay(*found, "hdr", Value(request.hdr), why)) {
      status_ = "Could not save the HDR setting: " + why;
    } else {
      status_ = "Turned " + found->title() + "'s HDR " + (request.hdr ? "on." : "off.");
      waits = kModeWaits;
      followed = [identity = *request.ranged, on = request.hdr](const ShownDisplay &each) {
        return each.identity == identity && each.hdrOn == on;
      };
    }
  }

  if (request.varied) {
    auto found = std::ranges::find(displays_, *request.varied, &ShownDisplay::identity);
    std::string why;
    if (found == displays_.end()) {
      status_ = "That display is no longer connected.";
    } else if (!writeDisplay(*found, "variableRefresh", Value(request.variable), why)) {
      status_ = "Could not save variable refresh: " + why;
    } else {
      status_ =
          "Turned " + found->title() + "'s variable refresh " + (request.variable ? "on." : "off.");
      followed = [identity = *request.varied, on = request.variable](const ShownDisplay &each) {
        return each.identity == identity && each.variableRefresh == on;
      };
    }
  }

  readNight();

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
    {
      Diagnostic error;
      auto store = domain::open({}, "system.display", error);
      for (auto &display : displays_) {
        const auto *color =
            store ? store->get(path::join({"displays", display.identity, "color"})) : nullptr;
        display.colorChosen = color && color->isString() ? std::string(color->asString()) : "";
      }
    }
    profiles_ = findProfiles();
    if (!followed || std::ranges::any_of(displays_, followed)) {
      break;
    }
    if (wait >= waits) {
      // The compositor does not try again until the setting changes, so it says what is so.
      auto refused = request.ranged && request.hdr
                         ? std::ranges::find(displays_, *request.ranged, &ShownDisplay::identity)
                         : displays_.end();
      if (std::string why; refused != displays_.end()) {
        (void)writeDisplay(*refused, "hdr", Value(false), why);
        status_ = "Could not turn on " + refused->title() + "'s HDR.";
      }
      break;
    }
    timer.setAfter(std::chrono::milliseconds(100));
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  for (const auto &display : displays_) {
    if (auto found = chosen_.find(display.identity); found != chosen_.end()) {
      found->second.set(scaleName(display, display.scale));
    }
    if (auto found = chosenMode_.find(display.identity); found != chosenMode_.end()) {
      found->second.set(modeName(shownMode(display)));
    }
    if (auto found = variable_.find(display.identity); found != variable_.end()) {
      found->second.set(display.variableRefresh);
    }
    if (auto found = hdr_.find(display.identity); found != hdr_.end()) {
      found->second.set(display.hdrOn);
    }
    if (auto found = white_.find(display.identity); found != white_.end()) {
      found->second.set(display.hdrWhite);
    }
  }
  transport.stop();
  busy_ = false;
  co_return true;
}
} // namespace desktop::settings
