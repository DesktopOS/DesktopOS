/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Xe3 display engine
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "audio.h"
#include "aux.h"
#include "cdclk.h"
#include "ddi.h"
#include "dmc.h"
#include "monitor.h"
#include "panelpower.h"
#include "phy.h"
#include "pipe.h"
#include "plan.h"
#include "registers.h"
#include "watermarks.h"

#include <array>
#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <cstdint>
#include <optional>
#include <utility>

namespace desktop::intel_gpu {

// The display engine of display 30.02, as Linux's xe display code drives it: pipe A driving the
// built-in eDP panel through port A, pipes B and C driving a monitor each through the Type-C ports,
// and what they share: DC states and the display microcontroller, power wells, the core clock and
// what is asked of the power controller for it, the display buffer and the memory bus. Everything
// that changes what is shared runs one at a time. See drivers/intelgpu/README.md for the order and
// what is left out.
class Engine {
public:
  static constexpr unsigned kMonitors = reg::kTypeC;
  // The pipe that drives `monitor`.
  static constexpr unsigned pipeOf(unsigned monitor) { return 1 + monitor; }

  Engine(base::Executor &executor, const Mmio &mmio);
  Engine(const Engine &) = delete;
  Engine &operator=(const Engine &) = delete;

  uint32_t read(uint32_t offset) const { return mmio_.read(offset); }

  // The built-in panel's AUX channel and the power it needs first, its power sequencer and
  // backlight, and its pipe.
  AuxChannel &aux() { return aux_; }
  base::Async<bool> powerAux();
  PanelPower &panelPower() { return panelPower_; }
  Pipe &panel() { return pipes_[0]; }
  // And any pipe: a monitor's is pipeOf its port.
  Pipe &pipe(unsigned index) { return pipes_[index]; }

  // Whether firmware left the panel lit, as the bind finds it, and everything else firmware lit put
  // out: a monitor, on any pipe. Before darken and initialize. Always true.
  bool lit() const;
  base::Async<bool> takeOver();

  // The state a lighting needs that does not change with it, as icl_display_core_init leaves it
  // with firmware's work already done: DC states off, the power wells pipe A, its port and AUX need
  // on and those it does not off, the VGA plane off, the DBUF's slices and MBUS for pipe A alone,
  // and the display microcontroller loaded from `firmware` where there is one. Logs what it found
  // and did. False if the engine is in no state to light the panel.
  bool initialize(const dmc::Firmware *firmware);

  // The core clock, and its PLL's VCO, in kHz; zero if the PLL is off. Firmware's until a monitor
  // needs a faster one.
  uint32_t cdclkKhz() const;
  uint32_t vcoKhz() const;
  // The fastest pixel clock a pipe takes, at the fastest core clock the driver can set.
  uint32_t fastestPixelClockKhz() const;

  // Everything between a dark panel and a lit one, in the order xe's modeset takes: DC states off,
  // the pipe's DMC on, panel power, the PHY's PLL, the DDI and its training, the transcoder and
  // pipe with the timing generator, the plane scanning out `surface`, and the backlight at `duty`.
  // False after logging which step failed, with the panel left dark.
  base::Async<bool> light(const PanelPlan &plan, const Surface &surface, uint32_t duty,
                          bool variable);

  // Everything back: the backlight, plane, pipe and transcoder off, the link and its PHY down, and
  // the panel's power off; and with no monitor lit, the DBUF down to one slice and, with a DMC
  // loaded, DC6 allowed. Always true.
  base::Async<bool> darken(const PanelPlan &plan);

  // Fixed or variable refresh on a pipe lit for `plan`, from the next frame.
  void setVariable(Pipe &pipe, const Plan &plan, bool variable);

  // A Type-C port's monitor. What is plugged in is read by identify, which is true if it is
  // something else than before; the PHY is the display's only meanwhile, or while the monitor is
  // lit.
  Monitor &monitor(unsigned index) { return monitors_[index]; }
  base::Async<bool> identify(unsigned index);

  // The monitor lit for `plan`, whose link may become another that carries it, showing `surface`:
  // the pipes already lit making room first. False after logging which step failed, with the
  // monitor left dark.
  base::Async<bool> lightMonitor(unsigned index, Plan &plan, const Surface &surface, bool variable);
  // And dark, the others taking its room, with no wait for a display that was taken away. Always
  // true.
  base::Async<bool> darkenMonitor(unsigned index, const Plan &plan);

  // What a lit monitor's short pulse asks for.
  base::Async<Monitor::Attention> attention(unsigned index);

  // The codec that carries monitors' sound powered, with DC states off, and with `wake` woken on
  // the audio controller's link; or let go. A lit monitor that takes sound is given it whether or
  // not the codec is powered. Always true.
  base::Async<bool> powerAudio(bool on, bool wake);

  // How many times the DMC has entered DC5, which it does on the way to DC6 too, since darkening
  // last allowed DC6.
  uint32_t dc5Entries() const;

  // Takes the display's interrupts from now on, which the GPU's interrupt carries
  // (Interrupts::onDisplay): each lit pipe's, and the Type-C ports' hot plug.
  void takeInterrupts();
  bool interrupting() const { return interrupting_; }

  // What the display raised, read and acknowledged as gen11_display_irq_handler does.
  void interrupt();

  // The hot plug pulses since the last call, a port a bit: long as a display comes or goes, and
  // short where one asks for attention. `pulsed` is notified of each.
  struct Pulses {
    unsigned longs = 0;
    unsigned shorts = 0;
  };
  Pulses takePulses() { return std::exchange(pulses_, {}); }
  bool pulsing() const { return pulses_.longs || pulses_.shorts; }
  base::Waiters &pulsed() { return pulsed_; }

private:
  // DC states: off, with the DMC's wakelock, as gen9_disable_dc_states does; and DC6 allowed, as
  // skl_enable_dc6 does, where a DMC is loaded, no pipe is lit and the codec needs no power.
  void disableDcStates();
  void allowDc6();
  void writeDcState(uint32_t state);
  bool loadDmc(const dmc::Firmware &firmware);
  void enablePipeDmc(unsigned pipe, bool enable);

  bool enableWell(unsigned index, unsigned fuse, const char *name);
  void disableWell(unsigned index, const char *name);
  bool powerPipe(unsigned pipe);
  void unpowerPipe(unsigned pipe);

  // The well the Type-C ports' registers are in, on, and off again where no port is claimed.
  bool powerPorts();
  void unpowerPorts();
  // A Type-C port's PHY and AUX channel for the display, and given back.
  base::Async<bool> claimPort(unsigned index);
  base::Async<bool> releasePort(unsigned index);

  // The lighting and darkening above, with the lock held.
  base::Async<bool> lightNow(const PanelPlan &plan, const Surface &surface, uint32_t duty,
                             bool variable);
  base::Async<bool> darkenNow(const PanelPlan &plan);
  base::Async<bool> lightMonitorNow(unsigned index, Plan &plan, const Surface &surface,
                                    bool variable);
  base::Async<bool> darkenMonitorNow(unsigned index, const Plan &plan);

  // Before `pipe` lights for `plan`, and after it is dark: the core clock, the power controller's
  // demand, and every lit pipe's share of the display buffer and the MBUS. False if the clock
  // cannot be as fast as the pipe needs.
  base::Async<bool> makeRoom(unsigned pipe, const Plan &plan);
  base::Async<bool> giveBack(unsigned pipe);
  // The pipes lit, a bit each.
  unsigned litPipes() const;
  bool monitorLit() const;
  // Each lit pipe's watermarks for its share now. A pipe whose plane changes with them gets a frame
  // to take them before this returns.
  base::Async<bool> shareBuffer();
  // The DBUF's slices and the MBUS for the lit pipes, from none lit; and for none, one slice and no
  // package C latency to keep to, as intel_dbuf_mbus_pre_ and post_ddb_update and
  // intel_program_dpkgc_latency leave them. False if a slice did not power up.
  bool enableBuffer();
  void shrinkBuffer();
  watermarks::Bus bus() const;
  // DBUF_CTL's trackers and MBUS_CTL's throttle for `bus`, and each lit pipe's credits.
  void programTrackers(const watermarks::Bus &bus);
  void programCredits(const watermarks::Bus &bus);
  void programPackageLatency();

  // The core clock's setting, which the driver changes only where its divider is one, and what the
  // lit pipes need of it.
  std::optional<cdclk::Setting> clock() const;
  base::Async<bool> setClock(const cdclk::Setting &to);
  std::optional<cdclk::Setting> neededClock() const;

  // The power controller told what the display drives, as intel_pmdemand.c tells it: the values for
  // the pipes lit, or firmware's where no monitor is; and with `least`, no less than it was last
  // told, for while the display changes.
  base::Async<bool> demand(bool least);

  void enableHotplug();
  void hotplug();

  base::Executor &executor_;
  const Mmio &mmio_;
  base::AsyncMutex lock_;
  std::array<Pipe, reg::kPipes> pipes_;
  AuxChannel aux_;
  C10Phy phy_;
  Ddi ddi_;
  PanelPower panelPower_;
  std::array<Monitor, kMonitors> monitors_;
  Audio audio_;
  bool audioPowered_ = false;

  // What memory's latencies are, and each lit pipe's picture, link rate, and whether its display
  // takes sound.
  struct Lit {
    watermarks::Picture picture;
    uint32_t linkKhz = 0;
    bool sound = false;
  };
  watermarks::Memory memory_;
  std::array<std::optional<Lit>, reg::kPipes> shown_;
  // The pipe the MBUS is joined for.
  std::optional<unsigned> joined_;
  // The core clock and demand firmware left.
  std::optional<cdclk::Setting> firmwareClock_;
  std::array<uint32_t, 2> firmwareDemand_{};
  bool demanded_ = false;

  bool dmcLoaded_ = false;
  // Each pipe's DMC's registers, which pipe C loses with its power.
  std::array<std::vector<std::pair<uint32_t, uint32_t>>, reg::kPipes> pipeDmcs_;
  uint32_t dc5Before_ = 0;
  bool interrupting_ = false;
  Pulses pulses_;
  base::Waiters pulsed_;
};
} // namespace desktop::intel_gpu
