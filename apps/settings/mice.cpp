/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mouse page
 *   Desktop Settings
 **********************************************************/
#include "mice.h"
#include <settings/pages.h>

#include <algorithm>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <settings/path.h>
#include <settings/registry.h>
#include <ui/host.h>
#include <utility>
#include <window.rpc.h>

namespace desktop::settings {
namespace {

// How wide a section of the page grows, as the Display page's do, and the captions of its rows at
// least, so they line up while their text fits.
constexpr float kWidest = 640;
constexpr float kCaptionWidth = 80;

// The speed slider's range and step, as system.mouse's schema gives them.
constexpr float kSlowest = 0.25f;
constexpr float kFastest = 4.0f;
constexpr float kStep = 0.05f;

// How long a speed waits after its slider last moved before it is written, as the form's sliders
// do.
constexpr std::chrono::milliseconds kSettle{500};

// What each setting is, as the page's tooltips say it.
constexpr const char *kSpeedTip =
    "How far the pointer moves for a given movement, at every speed: 2.0x moves it twice as far.";
constexpr const char *kAccelerationTip =
    "A quick movement takes the pointer further than a slow one over the same distance, so a "
    "careful movement is precise and a quick one crosses the screen.";
constexpr const char *kNaturalTip =
    "Reverses the wheel, so content moves the way the wheel's top edge does.";
constexpr const char *kWheelAccelerationTip =
    "A quick spin of the wheel scrolls further than a slow one. A detent at a time, or a slow "
    "turn, scrolls a detent each.";

std::string describe(SystemCallError status) {
  return "error " + std::to_string(static_cast<long>(status)) + ".";
}

// A speed on the slider's steps, with no more digits than a float holds, as the form writes one.
double stepped(float speed) {
  auto number = kSlowest + std::round((speed - kSlowest) / kStep) * kStep;
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.7g", number);
  return std::clamp(std::strtod(buffer, nullptr), double{kSlowest}, double{kFastest});
}

// A pointer that has anything to set: a tablet only for its wheel.
bool settable(::PointerKind kind, bool wheel) { return kind != ::PointerKind::TABLET || wheel; }

const char *kindName(::PointerKind kind) {
  switch (kind) {
  case ::PointerKind::POINTING_STICK:
    return "Pointing stick";
  case ::PointerKind::TABLET:
    return "Tablet";
  default:
    return "Mouse";
  }
}
} // namespace

std::string MousePage::speedName(double speed) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.7gx", speed);
  return buffer;
}

Form::Page MousePage::page() {
  return {.name = std::string(pages::kMouse.name),
          .heading = std::string(pages::kMouse.heading),
          .replaces = std::string(pages::kMouse.replaces),
          .view = [this] { return view(); },
          .shown = [this] { refresh(); },
          .status = [this] { return status_; }};
}

std::vector<ui::Element> MousePage::view() {
  using namespace ui;
  std::vector<Element> sections;
  std::vector<const Shown *> shown;
  for (const auto &pointer : pointers_) {
    if (settable(pointer.kind, pointer.wheel)) {
      shown.push_back(&pointer);
    }
  }

  if (!loaded_) {
    sections.push_back(label("mice-reading", "Reading the pointers…", LabelStyle::Secondary));
  } else if (shown.empty()) {
    sections.push_back(label("mice-none", "No mouse is connected.", LabelStyle::Secondary));
  }
  for (const auto *pointer : shown) {
    auto found = controls_.find(pointer->identity);
    if (found != controls_.end()) {
      sections.push_back(pointerView(*pointer, *found->second));
    }
  }
  for (auto &section : sections) {
    section.width = fill().atMost(kWidest);
  }
  return sections;
}

ui::Element MousePage::pointerView(const Shown &pointer, Controls &controls) {
  using namespace ui;
  // An element's key cannot hold a slash, which a HID pointer's identity has before its name.
  auto key = "mouse-" + pointer.identity;
  std::ranges::replace(key, '/', '|');
  std::vector<Element> parts;
  parts.push_back(label(key + "-name", pointer.name, LabelStyle::Heading));
  // What kind of pointer it is, unless its name says so already.
  auto lower = [](std::string text) {
    std::ranges::transform(text, text.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
  };
  if (lower(pointer.name).find(lower(kindName(pointer.kind))) == std::string::npos) {
    parts.push_back(label(key + "-kind", kindName(pointer.kind), LabelStyle::Secondary));
  }

  auto captioned = [&](std::string suffix, std::string caption, std::vector<Element> controls) {
    auto named = label(key + "-" + suffix + "-label", std::move(caption));
    named.width = content().atLeast(kCaptionWidth);
    controls.insert(controls.begin(), std::move(named));
    parts.push_back(row(key + "-" + suffix + "-row", std::move(controls)));
  };
  auto box = [&](std::string suffix, std::string title, const char *tip, ui::State<bool> &state,
                 std::string setting) {
    auto changed = [token = lifetime_.token(), this, identity = pointer.identity,
                    setting = std::move(setting), &state] {
      auto alive = token.lock();
      if (alive && *alive) {
        write(identity, setting, Value(state.get()));
      }
    };
    auto checked =
        checkbox(key + "-" + suffix, std::move(title), state.bind(), {lifetime_.token(), changed});
    checked.tooltip = tip;
    captioned(suffix, "", {std::move(checked)});
  };

  if (pointer.kind != ::PointerKind::TABLET) {
    auto moved = [token = lifetime_.token(), this, identity = pointer.identity] {
      auto alive = token.lock();
      if (alive && *alive) {
        settle(identity);
      }
    };
    auto track = slider(key + "-speed", "Speed", controls.speed.bind(), kSlowest, kFastest, kStep,
                        10 * kStep, {lifetime_.token(), moved});
    track.width = fill().atMost(Form::kControl);
    track.tooltip = kSpeedTip;
    auto readout = label(key + "-speed-value", speedName(stepped(controls.speed.get())));
    readout.width = content().atLeast(64);
    captioned("speed", "Speed", {std::move(track), std::move(readout)});
    box("acceleration", "Acceleration", kAccelerationTip, controls.acceleration, "acceleration");
  }
  if (pointer.wheel) {
    box("natural", "Natural scrolling", kNaturalTip, controls.naturalScrolling, "naturalScrolling");
    box("wheel", "Wheel acceleration", kWheelAccelerationTip, controls.wheelAcceleration,
        "wheelAcceleration");
  }
  return column(key, std::move(parts));
}

void MousePage::refresh() {
  if (!host_ || busy_) {
    return;
  }
  busy_ = true;
  host_->perform([this] { return read(); });
}

base::Async<bool> MousePage::read() {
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

  auto request = compositor.pointersRequest();
  request.setSince(0);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    status_ = "Could not read the pointers: " + describe(answer.status());
  } else {
    pointers_.clear();
    for (auto listed : answer.results().getPointers()) {
      pointers_.push_back({listed.getIdentity().cStr(), listed.getName().cStr(), listed.getKind(),
                           listed.getWheel()});
    }
    // Mice and sticks before tablets, each in the order the compositor found them.
    std::ranges::stable_partition(
        pointers_, [](const Shown &pointer) { return pointer.kind != ::PointerKind::TABLET; });
    for (const auto &pointer : pointers_) {
      auto &controls = controls_[pointer.identity];
      if (!controls) {
        controls = std::make_unique<Controls>();
      }
      // A speed still being moved keeps what its slider shows.
      if (std::ranges::find(unsettled_, pointer.identity) == unsettled_.end()) {
        load(pointer, *controls);
      }
    }
    loaded_ = true;
  }
  transport.stop();
  busy_ = false;
  co_return true;
}

// Each setting is the pointer's entry's, where it has one, and the domain's own otherwise, as the
// compositor reads them; the domain's own are its schema's defaults until someone sets them.
void MousePage::load(const Shown &pointer, Controls &controls) {
  Diagnostic error;
  auto store = domain::open({}, "system.mouse", error);
  if (!store) {
    return;
  }
  auto value = [&](const char *key) -> const Value * {
    if (const auto *own = store->get(path::join({"devices", pointer.identity, key}))) {
      return own;
    }
    return store->get(key);
  };
  if (const auto *speed = value("speed"); speed && speed->isNumber()) {
    controls.speed.set(static_cast<float>(speed->asNumber()));
  }
  for (auto [key, state] : {std::pair{"acceleration", &controls.acceleration},
                            std::pair{"naturalScrolling", &controls.naturalScrolling},
                            std::pair{"wheelAcceleration", &controls.wheelAcceleration}}) {
    if (const auto *flag = value(key); flag && flag->isBoolean()) {
      state->set(flag->asBoolean());
    }
  }
}

void MousePage::write(const std::string &identity, std::string_view key, Value value) {
  Diagnostic error;
  auto store = domain::open({}, "system.mouse", error);
  if (!store ||
      !store->set(path::join({"devices", identity, std::string(key)}), std::move(value), error) ||
      !store->save(error)) {
    status_ = "Could not save the mouse settings: " + error.format();
    return;
  }
  status_.clear();
}

void MousePage::settle(const std::string &identity) {
  if (!host_) {
    return;
  }
  if (!timer_.valid()) {
    timer_ = base::Timer::create();
  }
  if (std::ranges::find(unsettled_, identity) == unsettled_.end()) {
    unsettled_.push_back(identity);
  }
  timer_.setAfter(kSettle);
  if (!settling_) {
    settling_ = true;
    host_->perform([this, lifetime = lifetime_.token()] { return writeWhenSettled(lifetime); });
  }
}

// Waits for the timer, which each further move puts off, then writes every speed moved.
base::Async<bool> MousePage::writeWhenSettled(std::weak_ptr<bool> lifetime) {
  auto status = co_await base::Awaitable(executor_, timer_.handle());
  auto live = lifetime.lock();
  if (live && *live && (status == SystemCallError::kSuccess)) {
    for (const auto &identity : std::exchange(unsettled_, {})) {
      if (auto found = controls_.find(identity); found != controls_.end()) {
        write(identity, "speed", Value(stepped(found->second->speed.get())));
      }
    }
  }
  settling_ = false;
  co_return true;
}
} // namespace desktop::settings
