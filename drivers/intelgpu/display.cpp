/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The display engine and its outputs, served
 *   Desktop Drivers
 **********************************************************/
#include "display.h"

#include "wait.h"

#include <algorithm>
#include <base/channel.h>
#include <base/log.h>
#include <utility>

namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;

// The largest mode a monitor is lit at (Monitor::modes), which its framebuffer has room for.
constexpr Presenting::Size kLargest = {3840, 2160};

// How often to look at the ports while hot plug raises no interrupt; and how often to look again at
// a display that did not answer, as intel_hotplug_retry does, and how many times to look in all.
constexpr auto kPollPeriod = 2000ms;
constexpr auto kRetryPeriod = 1000ms;
constexpr unsigned kLooks = 6;
} // namespace

void Accelerators::serve(rpc::Display::Service::AcceleratorContext &context) {
  // The gate's calls wait for bring-up to decide, so a finished server can still have one.
  std::erase_if(accelerators_, [](const Accelerator &accelerator) {
    return accelerator.server->finished() && accelerator.server->idle();
  });
  auto pair = base::Channel::create();
  Accelerator accelerator;
  accelerator.service = make_(*context.replyTarget().server);
  accelerator.server =
      std::make_unique<rpc::Gpu::Server>(executor_, std::move(pair.first), *accelerator.service);
  accelerator.server->start();
  accelerators_.push_back(std::move(accelerator));
  context.handles.gpu = std::move(pair.second);
  context.reply();
}

void PanelLighting::setBrightness(uint16_t level, bool lit) {
  level_ = level;
  if (lit) {
    engine_.panelPower().setDuty(duty());
  }
}

base::Async<bool> MonitorLighting::light(const Surface &surface, bool variable) {
  auto lit = co_await engine_.lightMonitor(index_, plan_, surface, variable);
  if (!lit) {
    failed_();
  } else if (plan_.sound) {
    sound_.lit(index_);
  }
  co_return lit;
}

IntelDisplay::Screen::Screen(IntelDisplay &display, unsigned index)
    : lighting(display.engine_, index, display.sound_,
               [this, &display] {
                 failed = true;
                 display.due_ = true;
                 display.engine_.pulsed().notify();
               }),
      output(display.executor_, lighting, display.engine_.monitor(index).name(), kLargest),
      channels([this](const base::rpc::Server &caller) { output.forget(caller); }) {}

IntelDisplay::IntelDisplay(base::Executor &executor, Engine &engine, Memory &memory,
                           PanelPlan panel, uint16_t level, std::vector<uint8_t> panelEdid,
                           Accelerators::Make accelerate)
    : executor_(executor), engine_(engine), memory_(memory),
      accelerators_(executor, std::move(accelerate)), sound_(executor, engine),
      panelEdid_(std::move(panelEdid)), panelLighting_(engine, std::move(panel), level),
      panel_(executor, panelLighting_, "The panel",
             {panelLighting_.plan().timing.width, panelLighting_.plan().timing.height}),
      panelChannels_([this](const base::rpc::Server &caller) { panel_.forget(caller); }),
      lock_(executor) {
  for (unsigned index = 0; index < screens_.size(); ++index) {
    screens_[index] = std::make_unique<Screen>(*this, index);
  }
}

base::Async<bool> IntelDisplay::start(const PipeOutput::Canvas &canvas, bool keep) {
  auto lit = co_await panel_.start(canvas, keep);
  executor_.spawn(watchPorts());
  co_return lit;
}

void IntelDisplay::forget(const base::rpc::Server &caller) {
  std::erase_if(waiting_, [&caller](const OutputsContext &context) {
    return context.replyTarget().server == &caller;
  });
}

base::Async<bool> IntelDisplay::suspend() {
  asleep_.emplace(co_await lock_.lock());
  sound_.hold();
  co_await panel_.suspend();
  for (auto &screen : screens_) {
    co_await screen->output.suspend();
  }
  co_await sound_.suspend();
  co_return true;
}

base::Async<bool> IntelDisplay::resume() {
  if (!asleep_) {
    co_return true;
  }
  base::logInfo("The display engine entered DC5 %u time(s) between going dark and waking.",
                engine_.dc5Entries());
  co_await sound_.resume();
  co_await panel_.resume();
  auto changed = false;
  for (unsigned index = 0; index < screens_.size(); ++index) {
    changed = co_await look(index, true, false) || changed;
    co_await screens_[index]->output.resume();
  }
  if (changed) {
    this->changed();
  }
  sound_.settle();
  asleep_.reset();
  co_return true;
}

PipeOutput *IntelDisplay::outputOf(uint32_t identifier) {
  return !identifier                       ? &panel_
         : (identifier <= screens_.size()) ? &screens_[identifier - 1]->output
                                           : nullptr;
}

std::optional<Presenting::Size> IntelDisplay::size(uint32_t output) const {
  auto *found = const_cast<IntelDisplay *>(this)->outputOf(output);
  return found ? std::optional(found->size()) : std::nullopt;
}

base::Async<SystemCallError> IntelDisplay::present(uint32_t output, Image image,
                                                   std::function<void()> done) {
  auto *found = outputOf(output);
  if (!found) {
    co_return SystemCallError::kInvalid;
  }
  co_return co_await found->present(std::move(image), std::move(done));
}

base::Async<bool> IntelDisplay::release(const void *owner) {
  co_await panel_.release(owner);
  for (auto &screen : screens_) {
    co_await screen->output.release(owner);
  }
  co_return true;
}

bool IntelDisplay::takeInterrupts() {
  engine_.takeInterrupts();
  // What came or went before then is looked for once more.
  due_ = true;
  engine_.pulsed().notify();
  return true;
}

// The EDID of what is plugged into port `index`, or null where nothing that shows a picture is.
const std::vector<uint8_t> *IntelDisplay::edidOf(unsigned index) const {
  const auto &found = engine_.monitor(index).found();
  return (found && found->sink.displays()) ? &found->edid : nullptr;
}

base::Async<SystemCallError> IntelDisplay::light(unsigned index, const display::Timing &timing,
                                                 bool variable, bool hdr) {
  auto &screen = *screens_[index];
  auto &monitor = engine_.monitor(index);
  auto plan = monitor.plan(timing, hdr);
  if (!plan) {
    co_return SystemCallError::kNoCall;
  }

  // Its picture and the cursor's two, in memory the display reads through the GGTT.
  constexpr uint64_t kAlignment = 64 << 10;
  plan->stride = (timing.width * 4 + reg::kPlaneStrideUnit - 1) & ~(reg::kPlaneStrideUnit - 1);
  auto picture = (uint64_t{plan->stride} * timing.height + kAlignment - 1) & ~(kAlignment - 1);
  screen.memory = memory_.allocateScanout(picture + 2 * reg::kCursorBytes, "monitor's picture");
  if (!screen.memory) {
    co_return SystemCallError::kNoMemory;
  }
  auto address = screen.memory->ggtt();
  auto cursors = address + static_cast<uint32_t>(picture);
  plan->surfaces = {address, 0};
  plan->cursors = {cursors, cursors + reg::kCursorBytes};
  auto *bytes = screen.memory->bytes();
  PipeOutput::Canvas canvas{
      .surfaces = {bytes, nullptr},
      .cursors = {bytes + picture, bytes + picture + reg::kCursorBytes},
      .cached = true,
  };

  base::logInfo("%s: lighting %ux%u at %s, %u bits a color%s, over %u lane(s) at %u kHz.",
                monitor.name().c_str(), timing.width, timing.height,
                plan->describeRefresh().c_str(), plan->bitsPerPixel / 3, hdr ? " in HDR" : "",
                plan->link.lanes, plan->link.rateKhz);
  screen.lighting.prepare(std::move(*plan));
  if (screen.output.variable() != variable) {
    co_await screen.output.setVariable(variable);
  }
  screen.timing = timing;
  screen.edid = monitor.found()->edid;
  if (!co_await screen.output.start(canvas, false)) {
    co_await putOut(index);
    co_return SystemCallError::kUnexpected;
  }
  co_return SystemCallError::kSuccess;
}

base::Async<bool> IntelDisplay::putOut(unsigned index) {
  auto &screen = *screens_[index];
  if (screen.output.on()) {
    co_await screen.output.putOut();
  }
  screen.memory.reset();
  screen.edid.clear();
  screen.failed = false;
  co_return true;
}

base::Task IntelDisplay::watchPorts() {
  for (;;) {
    {
      auto held = co_await lock_.lock();
      due_ = false;
      auto pulses = engine_.takePulses();
      auto changed = false;
      for (unsigned index = 0; index < screens_.size(); ++index) {
        auto bit = 1u << index;
        changed = co_await look(index, pulses.longs & bit, pulses.shorts & bit) || changed;
      }
      if (changed) {
        this->changed();
      }
    }
    auto retrying = std::ranges::any_of(screens_, [](const auto &screen) { return screen->looks; });
    if (retrying || !engine_.interrupting()) {
      executor_.spawn(lookAgain(retrying ? kRetryPeriod : kPollPeriod));
    }
    while (!due_ && !engine_.pulsing()) {
      co_await engine_.pulsed();
    }
  }
}

base::Task IntelDisplay::lookAgain(std::chrono::milliseconds after) {
  co_await sleepFor(executor_, after);
  due_ = true;
  engine_.pulsed().notify();
}

bool IntelDisplay::unread(unsigned index) {
  auto &monitor = engine_.monitor(index);
  auto *edid = edidOf(index);
  return monitor.port().live() && (!monitor.found() || (edid && edid->empty()));
}

base::Async<bool> IntelDisplay::look(unsigned index, bool longPulse, bool shortPulse) {
  auto &screen = *screens_[index];
  auto &output = screen.output;
  auto &monitor = engine_.monitor(index);
  const auto &name = monitor.name();

  // A display that comes or goes pulses long, and so does one that starts again.
  auto live = monitor.port().live();
  longPulse = (std::exchange(screen.live, live) != live) || longPulse;
  if (longPulse) {
    screen.looks = kLooks;
  }
  auto identify = longPulse || (screen.looks && unread(index));
  if (shortPulse && !identify) {
    auto asked = co_await engine_.attention(index);
    identify = asked.identify;
    if (asked.retrain) {
      co_await output.relight();
    }
  }

  auto changed = false;
  if (identify) {
    changed = co_await engine_.identify(index);
    screen.looks = (screen.looks && unread(index)) ? screen.looks - 1 : 0;
    // An output stays lit only for the display it was lit for, and a display that came back between
    // two looks has lost its link.
    if (auto *edid = edidOf(index); output.on() && (!edid || (*edid != screen.edid))) {
      base::logInfo("%s's display went or changed; putting its output out.", name.c_str());
      co_await putOut(index);
      changed = true;
    } else if (output.shows() && (co_await engine_.attention(index)).retrain) {
      co_await output.relight();
    }
  }
  if (std::exchange(screen.failed, false) && output.on()) {
    base::logInfo("%s's output is out, as its display did not light again.", name.c_str());
    co_await putOut(index);
    changed = true;
  }
  co_return changed;
}

void IntelDisplay::changed() {
  ++generation_;
  for (auto &context : std::exchange(waiting_, {})) {
    describe(context);
  }
}

// The panel, then each port: the modes of a connected display are Monitor::modes', and an output is
// lit while its port has the display it was lit for.
void IntelDisplay::describe(OutputsContext &context) {
  context.results().setGeneration(generation_);
  auto outputs = context.results().initOutputs(static_cast<unsigned>(1 + screens_.size()));

  const auto &plan = panelLighting_.plan();
  const auto &timing = plan.timing;
  auto refresh = timing.refreshMillihertz();
  auto slowest = plan.minimumMillihertz();
  auto panel = outputs[0];
  panel.setIdentifier(0);
  panel.setConnector("eDP");
  panel.setBuiltIn(true);
  panel.setConnected(true);
  panel.setColorTransform(true);
  if (!panelEdid_.empty()) {
    panel.setEdid(capnp::Data::Reader(panelEdid_.data(), panelEdid_.size()));
  }
  display::setMode(panel.initModes(1)[0], timing.width, timing.height, refresh, false, slowest);
  panel.setLit(true);
  display::setMode(panel.initMode(), timing.width, timing.height, refresh, false,
                   panel_.variable() ? slowest : 0);

  for (unsigned index = 0; index < screens_.size(); ++index) {
    const auto &screen = *screens_[index];
    auto &monitor = engine_.monitor(index);
    auto output = outputs[1 + index];
    output.setIdentifier(1 + index);
    output.setConnector(monitor.name().c_str());
    output.setColorTransform(true);
    auto mode = output.initMode();
    if (screen.output.on()) {
      output.setLit(true);
      const auto &lit = screen.lighting.plan();
      auto slowest = screen.output.variable() ? lit.minimumMillihertz() : 0;
      display::setMode(mode, screen.timing.width, screen.timing.height,
                       screen.timing.refreshMillihertz(), false, slowest, lit.hdr.has_value());
    }
    auto *edid = edidOf(index);
    output.setConnected(edid != nullptr);
    if (!edid || edid->empty()) {
      continue;
    }
    output.setEdid(capnp::Data::Reader(edid->data(), edid->size()));
    auto offered = monitor.modes(engine_.fastestPixelClockKhz());
    auto modes = output.initModes(static_cast<unsigned>(offered.size()));
    for (unsigned at = 0; at < offered.size(); ++at) {
      const auto &[timing, slowest, hdr] = offered[at];
      display::setMode(modes[at], timing.width, timing.height, timing.refreshMillihertz(), false,
                       slowest, hdr);
    }
  }
  context.reply();
}

base::rpc::Handled IntelDisplay::outputs(OutputsContext context) {
  if (context.params().getSince() == generation_) {
    waiting_.push_back(std::move(context));
  } else {
    describe(context);
  }
  co_return;
}

base::rpc::Handled IntelDisplay::output(OutputContext context) {
  auto identifier = context.params().getIdentifier();
  auto *output = outputOf(identifier);
  if (!output) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  auto pair = base::Channel::create();
  auto &channels = identifier ? screens_[identifier - 1]->channels : panelChannels_;
  channels.serve(executor_, std::move(pair.first), *output);
  context.handles.output = std::move(pair.second);
  context.reply();
  co_return;
}

// The panel stays lit at its one mode; a monitor's output is lit at one of its display's modes, or
// put out. Either has the refresh asked for, fixed or variable, which changes on a lit one without
// lighting it again. Every setting is checked before anything changes; if lighting one fails, those
// this call lit are put out again.
base::rpc::Handled IntelDisplay::configure(ConfigureContext context) {
  auto held = co_await lock_.lock();
  struct Change {
    uint32_t identifier = 0;
    std::optional<display::Timing> timing;
    bool variable = false;
    bool hdr = false;
    std::optional<color::PipeColor> color;
  };
  auto settings = context.params().getOutputs();
  std::array<bool, 1 + Engine::kMonitors> named{};
  std::vector<Change> changes;
  std::optional<Change> panel;
  for (auto setting : settings) {
    auto identifier = setting.getIdentifier();
    if ((identifier >= named.size()) || std::exchange(named[identifier], true)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    Change change;
    change.identifier = identifier;
    if (!setting.getLit()) {
      if (!identifier) {
        context.fail(SystemCallError::kNoCall);
        co_return;
      }
      changes.push_back(std::move(change));
      continue;
    }

    auto mode = setting.getMode();
    auto refresh = mode.getRefreshMillihertz();
    auto minimum = mode.getMinimumRefreshMillihertz();
    const auto &plan = panelLighting_.plan();
    auto offered = identifier
                       ? engine_.monitor(identifier - 1).modes(engine_.fastestPixelClockKhz())
                       : std::vector<Monitor::Mode>{{plan.timing, plan.minimumMillihertz()}};
    auto chosen = std::ranges::find_if(offered, [&](const Monitor::Mode &each) {
      const auto &timing = each.timing;
      return (timing.width == mode.getWidth()) && (timing.height == mode.getHeight()) &&
             (!refresh || (timing.refreshMillihertz() == refresh));
    });
    if (setting.hasTransform()) {
      change.color = pipeColorOf(setting.getTransform());
    }
    if ((chosen == offered.end()) || (minimum && (minimum != chosen->minimumMillihertz)) ||
        (mode.getHdr() && !chosen->hdr) || (setting.hasTransform() && !change.color)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    change.variable = minimum != 0;
    change.hdr = mode.getHdr();
    if (!identifier) {
      panel = std::move(change);
      continue;
    }
    change.timing = chosen->timing;
    changes.push_back(std::move(change));
  }

  std::vector<unsigned> litHere;
  auto result = SystemCallError::kSuccess;
  auto changed = false;
  for (auto &change : changes) {
    auto index = change.identifier - 1;
    auto &screen = *screens_[index];
    auto &output = screen.output;
    auto was = output.on();
    if (!change.timing) {
      changed = was || changed;
      co_await putOut(index);
      continue;
    }
    if (was && (screen.timing == *change.timing) &&
        (screen.lighting.plan().hdr.has_value() == change.hdr)) {
      if (change.color) {
        co_await output.convert(std::move(*change.color));
      }
      if (output.variable() != change.variable) {
        co_await output.setVariable(change.variable);
        changed = true;
      }
      continue;
    }
    // The transform goes with the mode, so it is given while nothing is shown.
    co_await putOut(index);
    if (change.color) {
      co_await output.convert(std::move(*change.color));
    }
    auto before = engine_.monitor(index).found();
    result = co_await light(index, *change.timing, change.variable, change.hdr);
    // An output that was out and would not light is as it was, unless training found its link
    // slower: saying it changed would have the compositor, which lights what it finds out, try
    // again at once without end.
    changed = changed || was || (result == SystemCallError::kSuccess) ||
              (before != engine_.monitor(index).found());
    if (result != SystemCallError::kSuccess) {
      break;
    }
    litHere.push_back(index);
  }
  if (result != SystemCallError::kSuccess) {
    for (auto index : litHere) {
      co_await putOut(index);
    }
  } else if (panel) {
    if (panel->color) {
      co_await panel_.convert(std::move(*panel->color));
    }
    if (panel->variable != panel_.variable()) {
      co_await panel_.setVariable(panel->variable);
      changed = true;
    }
  }
  if (changed) {
    this->changed();
  }
  if (result != SystemCallError::kSuccess) {
    context.fail(result);
    co_return;
  }
  context.reply();
}

base::rpc::Handled IntelDisplay::accelerator(AcceleratorContext context) {
  accelerators_.serve(context);
  co_return;
}
} // namespace desktop::intel_gpu
