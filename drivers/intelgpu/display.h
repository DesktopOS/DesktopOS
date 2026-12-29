/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The display engine and its outputs, served
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "engine.h"
#include "memory.h"
#include "output.h"
#include "plan.h"
#include "present.h"
#include "sound.h"

#include <array>
#include <base/async.h>
#include <base/executor.h>
#include <base/rpc/server.h>
#include <chrono>
#include <cstdint>
#include <display.rpc.h>
#include <display/edid.h>
#include <display/outputs.h>
#include <functional>
#include <gpu.rpc.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace desktop::intel_gpu {

// Display as the device serves it, however the panel is lit, with what else the device asks of it.
class Screens : public rpc::Display::Service, public Presenting {
public:
  // `caller`'s Display channel has ended: drops the calls it left waiting here.
  virtual void forget(const base::rpc::Server &caller) = 0;

  // The "display-audio" class, where the display lights monitors: whether it is served, and a
  // caller of it.
  virtual bool carriesSound() const { return false; }
  virtual void serveSound(base::Channel) {}

  // Around a suspend to idle. Always true.
  virtual base::Async<bool> suspend() { co_return true; }
  virtual base::Async<bool> resume() { co_return true; }
};

// What answers Display.accelerator: each caller is served a Gpu service made for its connection,
// whose resources present.
class Accelerators {
public:
  using Make = std::function<std::unique_ptr<rpc::Gpu::Service>(const base::rpc::Server &caller)>;

  Accelerators(base::Executor &executor, Make make) : executor_(executor), make_(std::move(make)) {}

  void serve(rpc::Display::Service::AcceleratorContext &context);

private:
  // An accelerator's service and its server, destroyed server first since it refers to the
  // service.
  struct Accelerator {
    std::unique_ptr<rpc::Gpu::Service> service;
    std::unique_ptr<rpc::Gpu::Server> server;
  };

  base::Executor &executor_;
  Make make_;
  std::vector<Accelerator> accelerators_;
};

// The built-in panel's part of the engine, with its backlight.
class PanelLighting final : public Lighting {
public:
  PanelLighting(Engine &engine, PanelPlan plan, uint16_t level)
      : engine_(engine), plan_(std::move(plan)), level_(level) {}

  Pipe &pipe() override { return engine_.panel(); }
  const Plan &plan() const override { return plan_; }
  base::Async<bool> light(const Surface &surface, bool variable) override {
    return engine_.light(plan_, surface, duty(), variable);
  }
  base::Async<bool> darken() override { return engine_.darken(plan_); }
  void setVariable(bool variable) override {
    engine_.setVariable(engine_.panel(), plan_, variable);
  }
  std::optional<uint16_t> brightness() const override { return level_; }
  // The panel's light follows its duty cycle.
  float dimmest() const override {
    return plan_.pwmPeriod
               ? static_cast<float>(plan_.pwmFloor) / static_cast<float>(plan_.pwmPeriod)
               : 0;
  }
  void setBrightness(uint16_t level, bool lit) override;

private:
  // The backlight's duty for the level: the floor at 0, the whole period at 65535.
  uint32_t duty() const {
    return plan_.pwmFloor +
           static_cast<uint32_t>((uint64_t{plan_.pwmPeriod - plan_.pwmFloor} * level_) / 0xffff);
  }

  Engine &engine_;
  PanelPlan plan_;
  uint16_t level_;
};

// A monitor's part of it, for the plan it was last given.
class MonitorLighting final : public Lighting {
public:
  // `sound` is told of a monitor that takes sound, and `failed` when lighting fails.
  MonitorLighting(Engine &engine, unsigned index, Sound &sound, std::function<void()> failed)
      : engine_(engine), index_(index), sound_(sound), failed_(std::move(failed)) {}

  void prepare(Plan plan) { plan_ = std::move(plan); }

  Pipe &pipe() override { return engine_.pipe(Engine::pipeOf(index_)); }
  const Plan &plan() const override { return plan_; }
  base::Async<bool> light(const Surface &surface, bool variable) override;
  base::Async<bool> darken() override {
    sound_.dark(index_);
    return engine_.darkenMonitor(index_, plan_);
  }
  void setVariable(bool variable) override { engine_.setVariable(pipe(), plan_, variable); }

private:
  Engine &engine_;
  unsigned index_;
  Sound &sound_;
  std::function<void()> failed_;
  Plan plan_;
};

// Display for the engine lit by the driver: the panel, output 0, always lit at its one mode, and
// each USB-C port's monitor, dark until a caller lights it. Hot plug is watched for as long as this
// runs: a monitor that goes away puts its output out, and one whose link fails is trained again.
// See drivers/intelgpu/README.md#monitors.
class IntelDisplay final : public Screens {
public:
  // `panelEdid` is the panel's, or empty.
  IntelDisplay(base::Executor &executor, Engine &engine, Memory &memory, PanelPlan panel,
               uint16_t level, std::vector<uint8_t> panelEdid, Accelerators::Make accelerate);

  // The panel lit for the first time on `canvas`, with `keep` showing what its first surface holds,
  // and then the ports watched. False if the panel did not light.
  base::Async<bool> start(const PipeOutput::Canvas &canvas, bool keep);

  void forget(const base::rpc::Server &caller) override;
  bool carriesSound() const override { return true; }
  void serveSound(base::Channel client) override { sound_.serve(std::move(client)); }
  // The outputs dark while the machine sleeps, each keeping its mode; and lit again as it wakes,
  // a monitor's only if it is still there. Calls to configure wait meanwhile.
  base::Async<bool> suspend() override;
  base::Async<bool> resume() override;

  std::optional<Size> size(uint32_t output) const override;
  base::Async<SystemCallError> present(uint32_t output, Image image,
                                       std::function<void()> done) override;
  base::Async<bool> release(const void *owner) override;
  bool takeInterrupts() override;
  void displayInterrupt() override { engine_.interrupt(); }

  base::rpc::Handled outputs(OutputsContext context) override;
  base::rpc::Handled output(OutputContext context) override;
  base::rpc::Handled configure(ConfigureContext context) override;
  base::rpc::Handled accelerator(AcceleratorContext context) override;

private:
  // A monitor's output, the memory it scans out while it is lit, and what it was lit for.
  struct Screen {
    Screen(IntelDisplay &display, unsigned index);

    MonitorLighting lighting;
    PipeOutput output;
    display::OutputChannels channels;
    std::unique_ptr<Buffer> memory;
    display::Timing timing;
    std::vector<uint8_t> edid;
    // Whether something is plugged into its port, as last seen; how many more times to look at a
    // display that did not answer; and whether lighting it again failed.
    bool live = false;
    unsigned looks = 0;
    bool failed = false;
  };

  PipeOutput *outputOf(uint32_t identifier);
  const std::vector<uint8_t> *edidOf(unsigned index) const;

  // Lights monitor `index` at `timing`, at its fixed refresh or its variable one and in HDR or not,
  // or puts it out and lets its memory go, with the lock held.
  base::Async<SystemCallError> light(unsigned index, const display::Timing &timing, bool variable,
                                     bool hdr);
  base::Async<bool> putOut(unsigned index);

  base::Task watchPorts();
  base::Task lookAgain(std::chrono::milliseconds after);
  // Looks at port `index` after its pulses, or because it was due. True if what its output reports
  // changed.
  base::Async<bool> look(unsigned index, bool longPulse, bool shortPulse);
  // Whether it has a display that did not answer, or whose EDID did not.
  bool unread(unsigned index);

  void describe(OutputsContext &context);
  // What outputs reports has changed.
  void changed();

  base::Executor &executor_;
  Engine &engine_;
  Memory &memory_;
  Accelerators accelerators_;
  Sound sound_;
  std::vector<uint8_t> panelEdid_;
  PanelLighting panelLighting_;
  PipeOutput panel_;
  display::OutputChannels panelChannels_;
  std::array<std::unique_ptr<Screen>, Engine::kMonitors> screens_;
  // One change at a time: configure, hot plug, and suspending until the machine has woken.
  base::AsyncMutex lock_;
  std::optional<base::AsyncMutex::Guard> asleep_;
  uint32_t generation_ = 1;
  std::vector<OutputsContext> waiting_;
  // Whether watchPorts has something to look at besides pulses.
  bool due_ = false;
};
} // namespace desktop::intel_gpu
