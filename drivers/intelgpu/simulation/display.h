/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Simulated Xe3 display engine for host tests
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <base/clock.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// The display engine's registers as the driver's code sees them, for running that code on the build
// machine: each write remembered in order, the acknowledgements and status bits a request brings,
// the PHYs' message buses, the AUX channels with a sink's DPCD and EDID behind them, link training,
// and frames that pass, latch the planes and raise interrupts. It takes no pictures, and holds the
// driver to the rules a wrong order would break: a pipe's and a port's registers written only while
// their power wells are on and DC states off, a PHY spoken to only while the display owns it, and
// display buffer shares that never overlap. What it accepts is what Linux's code waits for, so
// passing says that the driver keeps to that order, not that the hardware agrees.
namespace desktop::intel_gpu::simulation {

using Clock = base::MonotonicClock;

// A sink on a port's AUX channel.
struct Sink {
  bool present = false;
  std::map<uint32_t, uint8_t> dpcd;
  std::vector<uint8_t> edid;
  // The fastest rate, in LINK_BW_SET's units, and most lanes the cable trains at, and the swing and
  // pre-emphasis levels it needs.
  uint8_t trainsRate = 0x1e;
  uint8_t trainsLanes = 4;
  uint8_t needsSwing = 0;
  uint8_t needsPreemphasis = 0;
  // Training that has succeeded is kept until the link is stopped.
  bool clockRecovered = false;
  bool equalized = false;
  uint8_t segment = 0;
  uint8_t offset = 0;
};

struct Port {
  const char *name;
  uint32_t block;       // its registers in the PICA
  uint32_t ddi;         // DDI_BUF_CTL
  uint32_t portSelect;  // TRANS_DDI_FUNC_CTL's
  uint32_t clockSelect; // TRANS_CLK_SEL's
  int typeC;            // which Type-C port, or -1
  Sink sink;
  // The PHY's registers over the message bus, a lane each.
  std::array<std::map<uint16_t, uint8_t>, 2> phy;
  // What the PHY's SRAM was written, by address.
  std::map<uint16_t, uint16_t> sram;
  unsigned messages = 0;
};

struct Pipe {
  bool running = false;
  Clock::time_point started{};
  uint32_t frames = 0;
  // PLANE_SURF and PLANE_BUF_CFG as armed, and as the last frame latched them.
  bool armed = false;
  uint32_t surface = 0, surfaceLive = 0;
  uint32_t buffer = 0, bufferLive = 0;
  bool cursorArmed = false;
  uint32_t cursor = 0, cursorLive = 0;
  // Which of pipe A's color registers' two arming writes, GAMMA_MODE's and PIPE_CSC_MODE's, the
  // next frame latches, and the frames that last latched each, the plane and the cursor.
  bool gammaArmed = false, matrixArmed = false;
  uint32_t surfaceFrame = 0, cursorFrame = 0, gammaFrame = 0, matrixFrame = 0;
};

class Display {
public:
  static constexpr unsigned kPipes = 3;
  static constexpr auto kFrame = std::chrono::microseconds(16'667);

  Display() {
    // What firmware leaves: the first power well on, every fuse blown, and the CD clock at 288 MHz
    // from a 614.4 MHz VCO.
    values_[0x45404] = 0x3;
    values_[0x42000] = ~0u;
    values_[0x46000] = 0;
    values_[0x46008] = 0x8f00fffe;
    values_[0x46070] = 0xc0000010;
    values_[0x45780] = 0x009b0000;
    values_[0x45784] = 0x009b009b;
    values_[0x45788] = 0x009b009b;
    values_[0x4578c] = 0x0000000c;
    values_[0x45700] = 0x00000442;
  }

  uint32_t read(uint32_t offset) {
    Clock::advance(std::chrono::nanoseconds(500));
    tick();
    return value(offset);
  }

  void write(uint32_t offset, uint32_t written) {
    Clock::advance(std::chrono::nanoseconds(200));
    tick();
    writes.emplace_back(offset, written);
    store(offset, written);
  }

  // Every write in order.
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  // Rules broken, as they were.
  std::vector<std::string> broken;

  std::array<Port, 3> ports = {
      Port{"A", 0x16fa00, 0x64000, 1u << 27, 1u << 28, -1, {}, {}, {}, 0},
      Port{"TC1", 0x16f200, 0x64300, 4u << 27, 6u << 28, 0, {}, {}, {}, 0},
      Port{"TC2", 0x16f400, 0x64400, 5u << 27, 7u << 28, 1, {}, {}, {}, 0}};
  std::array<Pipe, kPipes> pipes;
  // The pin assignment the port controller gives a plugged Type-C port, as TCSS_DDI_STATUS holds
  // it: 3 is C (four lanes), 4 D (two), 5 E (four).
  std::array<uint32_t, 2> pinAssignment = {3, 3};

  uint32_t peek(uint32_t offset) { return value(offset); }

  // A display plugged into a Type-C port, or taken out.
  void plug(unsigned typeC, bool present) {
    ports[1 + typeC].sink.present = present;
    ports[1 + typeC].sink.clockRecovered = ports[1 + typeC].sink.equalized = false;
    pulse(typeC, true);
  }

  // The hot plug pin's pulse: long as a display comes or goes, short where a sink asks for
  // attention.
  void pulse(unsigned typeC, bool longPulse) {
    auto control = 0x16f270 + 0x200 * typeC;
    if (values_[control] & (1u << 2)) {
      values_[control] |= longPulse ? 2u : 1u;
      raise(0x16fe50, 1u << (16 + typeC));
    }
  }

  // Whether anything enabled waits for the driver.
  bool interrupting() {
    tick();
    return (values_[0x44200] & (1u << 31)) && pending();
  }

  // When the next frame starts on a running pipe.
  Clock::time_point nextFrame() {
    tick();
    auto next = Clock::time_point::max();
    for (const auto &pipe : pipes) {
      if (pipe.running) {
        next = std::min(next, pipe.started + kFrame * (pipe.frames + 1));
      }
    }
    return next;
  }

  bool shows(unsigned pipe, uint32_t surface) {
    tick();
    return pipes[pipe].running && (pipes[pipe].surfaceLive == surface);
  }

  void breaks(const char *format, auto... arguments) {
    char text[200];
    snprintf(text, sizeof(text), format, arguments...);
    if (std::find(broken.begin(), broken.end(), text) == broken.end()) {
      broken.emplace_back(text);
    }
  }

private:
  Port *portAt(uint32_t offset, uint32_t &within) {
    for (auto &port : ports) {
      if ((offset >= port.block) && (offset < port.block + 0x100)) {
        within = offset - port.block;
        return &port;
      }
    }
    return nullptr;
  }

  bool wellOn(unsigned index) { return values_[0x45404] & (2u << (2 * index)); }
  bool pipePowered(unsigned pipe) { return wellOn(5 + pipe); }

  // A Type-C port's PHY belongs to the display while it owns it; the panel's always does.
  bool owned(const Port &port) { return (port.typeC < 0) || (values_[port.block] & (1u << 6)); }

  uint32_t value(uint32_t offset) {
    auto held = values_[offset];
    uint32_t within = 0;
    if (auto *port = portAt(offset, within)) {
      switch (within) {
      case 0x00: { // PORT_BUF_CTL1: out of reset, idle, and the Type-C subsystem's power as asked
        auto result = (held & ~((1u << 7) | (1u << 4))) | (1u << 24);
        result |= (values_[port->ddi] & (1u << 31)) ? 0 : 1u << 7;
        result |= (held & (1u << 5)) ? 1u << 4 : 0;
        return result;
      }
      case 0x04: // PORT_BUF_CTL2: a lane's PHY status follows its reset
        return (held & ~((3u << 28) | (3u << 24))) | ((held >> 2) & (3u << 28));
      case 0x60: // PORT_CLOCK_CTL: each request acknowledged
        return (held & ~0x55000000u) | ((held >> 1) & 0x55000000u);
      default:
        return held;
      }
    }
    if ((offset >= 0x161500) && (offset < 0x161508)) { // TCSS_DDI_STATUS
      auto typeC = (offset - 0x161500) / 4;
      const auto &port = ports[1 + typeC];
      auto ready = port.sink.present && (values_[port.block] & (1u << 5));
      return ready ? (pinAssignment[typeC] << 25) | (1u << 2) | 1u : 0;
    }
    switch (offset) {
    case 0x45404: // the power wells' state follows their requests
      return (held & 0xaaaaaaaau) | ((held >> 1) & 0x55555555u);
    case 0x16fe04:
      return (held & (1u << 31)) | ((held >> 1) & (1u << 30));
    case 0x8f140:
      return (held & ~(1u << 15)) | ((held >> 16) & (1u << 15));
    case 0x45008:
    case 0x44fe8:
    case 0x44300:
    case 0x44304:
      return (held & ~(1u << 30)) | ((held >> 1) & (1u << 30));
    case 0x46070:
      return (held & ~(1u << 22)) | (1u << 30) | ((held >> 1) & (1u << 22));
    case 0x45234: // PM demand and the Type-C power mailbox finish at once
      return held & ~(1u << 31);
    case 0x161300:
      return held & ~(1u << 31);
    case 0xc7200:
      return (values_[0xc7204] & 1) ? 0x80000008u : 0;
    case 0x16fe50: { // which Type-C ports have a display
      uint32_t live = 0;
      for (unsigned typeC = 0; typeC < 2; ++typeC) {
        live |= ports[1 + typeC].sink.present ? 1u << (16 + typeC) : 0;
      }
      return live;
    }
    case 0x44200: {
      auto pendingNow = held & (1u << 31);
      for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
        pendingNow |= pipeRaised(pipe) ? 1u << (16 + pipe) : 0;
      }
      pendingNow |= southRaised() ? 1u << 23 : 0;
      return pendingNow;
    }
    default:
      break;
    }
    for (const auto &port : ports) {
      if (offset == port.ddi) {
        return (held & ~(1u << 28)) | ((held >> 1) & (1u << 28));
      }
    }
    for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
      switch (offset - 0x1000 * pipe) {
      case 0x60544: // DP_TP_STATUS: idle patterns sent
        return 1u << 25;
      case 0x6042c:
        return 0;
      case 0x70008:
        return (held & ~(1u << 30)) | (pipes[pipe].running ? 1u << 30 : 0);
      case 0x70000: { // a line behind, and a frame's registers latch as it starts
        auto total = values_[0x60424 + 0x1000 * pipe] + 1;
        auto latch = total - (values_[0x60420 + 0x1000 * pipe] & 0xffff);
        auto since = (Clock::peek() - pipes[pipe].started) % kFrame;
        return static_cast<uint32_t>((latch - 1 + since * int64_t{total} / kFrame) % total);
      }
      case 0x70040:
        return pipes[pipe].frames;
      case 0x701ac:
        return pipes[pipe].surfaceLive;
      case 0x700ac:
        return pipes[pipe].cursorLive;
      default:
        break;
      }
    }
    return held;
  }

  void store(uint32_t offset, uint32_t written) {
    uint32_t within = 0;
    auto *port = portAt(offset, within);
    auto modeset = (port && (within != 0x70)) || ((offset >= 0x60000) && (offset < 0x79000));
    if (modeset && ((values_[0x45504] & 3) == 2)) {
      breaks("register %x was written with DC6 allowed", offset);
    }
    if (port) {
      if ((port->typeC >= 0) && (within != 0x70) && !(value(0x16fe04) & (1u << 30))) {
        breaks("port %s's register %x was written with the ports' power off", port->name, offset);
      }
      if ((within == 0x40) || (within == 0x44)) {
        message(*port, (within - 0x40) / 4, written);
        return;
      }
      if ((within == 0x48) || (within == 0x4c)) { // write one to clear
        values_[offset] &= ~(written & 0x80008000u);
        return;
      }
      if (within == 0x10) {
        aux(*port, written);
        return;
      }
      if (within == 0x70) { // the pulses seen are cleared by writing them back
        values_[offset] = (written & ~0x33u) | (values_[offset] & 0x33u & ~written);
        return;
      }
      if ((within == 0x00) && (port->typeC >= 0) && (written & (1u << 6)) &&
          !(value(offset) & (1u << 4))) {
        breaks("port %s's PHY was taken before its power came on", port->name);
      }
      values_[offset] = written;
      return;
    }
    for (uint32_t block : {0x44400u, 0x44410u, 0x44420u, 0x44440u, 0x44460u, 0x16fe50u, 0xc4000u}) {
      if (offset == block + 8) { // an interrupt identity register
        values_[offset] &= ~written;
        return;
      }
    }
    if (((offset >= 0x60000) && (offset < 0x63000)) || ((offset & 0xfff8000) == 0x70000) ||
        ((offset & 0xfff8000) == 0x78000)) {
      auto dss = (offset & ~0x7ffu) == 0x78000; // whose pipes are 200h apart
      auto pipe = dss ? (offset - 0x78000) / 0x200 : ((offset & 0x7fff) / 0x1000);
      if ((pipe < kPipes) && !pipePowered(pipe) && ((offset & 0xfff) != 0x3c)) {
        breaks("pipe %c's register %x was written with its power well off", 'A' + pipe, offset);
      }
    }
    // The LUTs' data, and the CSC's offsets and coefficients.
    if (((offset == 0x4a404) || (offset == 0x4a488) ||
         ((offset >= 0x49010) && (offset < 0x49028)) ||
         ((offset >= 0x49030) && (offset < 0x4904c))) &&
        (pipes[0].gammaArmed || pipes[0].matrixArmed)) {
      breaks("pipe A's color register %x was written before the last change latched", offset);
    }
    pipes[0].gammaArmed |= pipes[0].running && (offset == 0x4a480);
    pipes[0].matrixArmed |= pipes[0].running && (offset == 0x49028);
    values_[offset] = written;

    for (auto &port : ports) {
      if ((offset == port.ddi) && !(written & (1u << 31))) {
        port.sink.clockRecovered = port.sink.equalized = false;
      }
    }
    for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
      auto &state = pipes[pipe];
      switch (offset - 0x1000 * pipe) {
      case 0x70008:
        run(pipe, written & (1u << 31));
        break;
      case 0x7019c: // PLANE_SURF arms the plane
        state.armed = true;
        state.surface = written & ~0xfffu;
        state.buffer =
            (values_[0x70180 + 0x1000 * pipe] & (1u << 31)) ? values_[0x7027c + 0x1000 * pipe] : 0;
        if (!(values_[0x70180 + 0x1000 * pipe] & (1u << 31))) {
          state.surface = 0;
        }
        break;
      case 0x70084:
        state.cursorArmed = true;
        state.cursor = written & ~0xfffu;
        break;
      default:
        break;
      }
    }
  }

  // The transcoder starts only on a clock from a port whose link it drives.
  void run(unsigned pipe, bool enabled) {
    auto &state = pipes[pipe];
    if (enabled == state.running) {
      return;
    }
    if (!enabled) {
      state = {};
      return;
    }
    auto function = values_[0x60400 + 0x1000 * pipe];
    auto clock = values_[0x46140 + 4 * pipe];
    auto fed = false;
    for (auto &port : ports) {
      if ((function & (0xfu << 27)) == port.portSelect) {
        fed = (clock == port.clockSelect) && (values_[port.block + 0x60] & (1u << 31)) &&
              (values_[port.ddi] & (1u << 31)) && port.sink.equalized;
      }
    }
    if (!fed || !(function & (1u << 31))) {
      breaks("transcoder %c was started without a trained link (%08x, clock %08x)", 'A' + pipe,
             function, clock);
      return;
    }
    state.running = true;
    state.started = Clock::peek();
    state.frames = 0;
  }

  // Frames that have passed: what is armed latches at each, and its interrupts are raised.
  void tick() {
    for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
      auto &state = pipes[pipe];
      if (!state.running) {
        continue;
      }
      auto frames = static_cast<uint32_t>((Clock::peek() - state.started) / kFrame);
      if (frames == state.frames) {
        continue;
      }
      state.frames = frames;
      uint32_t raised = 1u << 0;
      if (std::exchange(state.armed, false)) {
        state.surfaceLive = state.surface;
        state.bufferLive = state.buffer;
        state.surfaceFrame = frames;
        raised |= 1u << 3;
        checkBuffers();
      }
      if (std::exchange(state.cursorArmed, false)) {
        state.cursorLive = state.cursor;
        state.cursorFrame = frames;
      }
      state.gammaFrame = std::exchange(state.gammaArmed, false) ? frames : state.gammaFrame;
      state.matrixFrame = std::exchange(state.matrixArmed, false) ? frames : state.matrixFrame;
      values_[0x60a70 + 0x1000 * pipe] &= ~(1u << 30); // the push that began it
      raise(0x44400 + 0x10 * pipe, raised);
    }
  }

  // Every running plane's share of the display buffer inside slices that are on, and none in
  // another's.
  void checkBuffers() {
    auto joined = values_[0x4438c] & (1u << 31);
    std::vector<std::pair<uint32_t, uint32_t>> shares;
    for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
      auto buffer = pipes[pipe].bufferLive;
      if (!pipes[pipe].running || !buffer) {
        continue;
      }
      auto base = (!joined && pipe) ? 2048u : 0u;
      auto start = base + (buffer & 0xfff), end = base + ((buffer >> 16) & 0xfff);
      if ((end >= 4096) || (!joined && (end >= base + 2048)) || (end < start)) {
        breaks("pipe %c's plane has buffer %u to %u", 'A' + pipe, start, end);
      }
      constexpr uint32_t kSlices[] = {0x45008, 0x44fe8, 0x44300, 0x44304};
      for (auto slice = start / 1024; slice <= end / 1024 && slice < 4; ++slice) {
        if (!(values_[kSlices[slice]] & (1u << 31))) {
          breaks("pipe %c's plane has buffer in slice %u, which is off", 'A' + pipe, slice);
        }
      }
      for (const auto &other : shares) {
        if ((start <= other.second) && (other.first <= end)) {
          breaks("two pipes' planes share buffer %u to %u", start, end);
        }
      }
      shares.emplace_back(start, end);
    }
    if (joined && (shares.size() > 1)) {
      breaks("the memory bus is joined with %u pipes on", static_cast<unsigned>(shares.size()));
    }
  }

  // Latched into a block's identity register where its mask lets it.
  void raise(uint32_t block, uint32_t bits) {
    auto latched = bits & ~values_[block + 4];
    values_[block + 8] |= latched;
    if ((block == 0x16fe50) && (latched & values_[block + 0xc])) {
      raise(0xc4000, 1u << 31);
    }
  }
  bool pipeRaised(unsigned pipe) {
    auto block = 0x44400 + 0x10 * pipe;
    return values_[block + 8] & values_[block + 0xc];
  }
  bool southRaised() { return values_[0xc4008] & values_[0xc400c]; }
  bool pending() {
    for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
      if (pipeRaised(pipe)) {
        return true;
      }
    }
    return southRaised();
  }

  // One message over a lane's bus, done as it is sent.
  void message(Port &port, unsigned lane, uint32_t written) {
    auto status = port.block + 0x48 + 4 * lane;
    values_[port.block + 0x40 + 4 * lane] = written & ~((1u << 31) | (1u << 15));
    if (!(written & (1u << 31))) {
      return;
    }
    ++port.messages;
    if (!owned(port)) {
      breaks("port %s's PHY was spoken to while the display did not own it", port.name);
      return;
    }
    auto address = static_cast<uint16_t>(written & 0xfff);
    auto data = static_cast<uint8_t>(written >> 16);
    auto command = (written >> 27) & 0xf;
    auto &registers = port.phy[lane];
    if (command == 3) {
      values_[status] = (1u << 31) | (4u << 27) | (uint32_t{registers[address]} << 16);
      return;
    }
    registers[address] = data;
    if (command == 2) {
      values_[status] = (1u << 31) | (5u << 27);
    }
    if ((address == 0xc04) && (command == 2)) { // a C20's SRAM word, written by its low byte
      auto at = static_cast<uint16_t>((registers[0xc03] << 8) | registers[0xc02]);
      port.sram[at] = static_cast<uint16_t>((registers[0xc05] << 8) | data);
    }
  }

  // One AUX transaction, done as it is sent.
  void aux(Port &port, uint32_t written) {
    auto control = port.block + 0x10;
    if (!(written & (1u << 31))) {
      values_[control] = written & 0x000fffffu;
      return;
    }
    auto size = (written >> 20) & 0x1f;
    std::vector<uint8_t> sent;
    for (unsigned at = 0; at < size; ++at) {
      sent.push_back(
          static_cast<uint8_t>(values_[port.block + 0x14 + (at & ~3u)] >> (24 - 8 * (at & 3))));
    }
    auto reply = answer(port, sent);
    auto kept = written & 0x000fffffu;
    if (reply.empty()) { // nothing answered
      Clock::advance(std::chrono::microseconds(1600));
      values_[control] = kept | (1u << 30) | (1u << 28);
      return;
    }
    for (size_t at = 0; at < reply.size(); at += 4) {
      uint32_t packed = 0;
      for (size_t byte = 0; byte < 4; ++byte) {
        packed = (packed << 8) | ((at + byte < reply.size()) ? reply[at + byte] : 0);
      }
      values_[port.block + 0x14 + static_cast<uint32_t>(at)] = packed;
    }
    values_[control] = kept | (1u << 30) | (static_cast<uint32_t>(reply.size()) << 20);
  }

  std::vector<uint8_t> answer(Port &port, const std::vector<uint8_t> &sent) {
    auto &sink = port.sink;
    auto powered = (port.typeC < 0) ? (values_[0xc7204] & (1u | (1u << 3))) != 0 : owned(port);
    if (!(values_[port.block + 0x10] & (1u << 19))) {
      breaks("port %s's AUX channel was used without its power", port.name);
    }
    if (!sink.present || !powered || (sent.size() < 3)) {
      return {};
    }
    auto command = sent[0] >> 4;
    auto address = (uint32_t{sent[0] & 0xfu} << 16) | (uint32_t{sent[1]} << 8) | sent[2];
    auto length = (sent.size() > 3) ? size_t{sent[3]} + 1 : 0;
    std::vector<uint8_t> reply{0};
    if (command == 9) {
      for (size_t at = 0; at < length; ++at) {
        reply.push_back(readDpcd(port, address + static_cast<uint32_t>(at)));
      }
    } else if (command == 8) {
      for (size_t at = 0; at < length; ++at) {
        sink.dpcd[address + static_cast<uint32_t>(at)] = sent[4 + at];
      }
      if (address == 0x102) {
        train(port);
      }
    } else if (!(command & 1)) { // I2C writes: the segment pointer, or an offset into the EDID
      if (length && (address == 0x30)) {
        sink.segment = sent[4];
      } else if (length) {
        sink.offset = sent[4];
      }
    } else {
      if (sink.edid.empty()) {
        return {0x40};
      }
      for (size_t at = 0; at < length; ++at) {
        auto from = size_t{sink.segment} * 256 + sink.offset++;
        reply.push_back((from < sink.edid.size()) ? sink.edid[from] : 0);
      }
      if (!(command & 4)) {
        sink.segment = 0;
      }
    }
    return reply;
  }

  // Whether what the port sends is what the sink was told to expect.
  bool sending(const Port &port, uint8_t pattern) {
    auto &sink = const_cast<Port &>(port).sink;
    auto lanes = sink.dpcd[0x101] & 0x1fu;
    auto rate = sink.dpcd[0x100];
    auto ddi = values_[port.ddi];
    if (!(ddi & (1u << 31)) || !(values_[port.block + 0x60] & (1u << 31))) {
      return false;
    }
    if ((((ddi >> 1) & 7) + 1 != lanes) || (rate && (values_[port.ddi + 0x30] != rate * 27'000u))) {
      breaks("port %s's link was told of %u lanes at %02x and sent %u at %u kHz", port.name, lanes,
             rate, ((ddi >> 1) & 7) + 1, values_[port.ddi + 0x30]);
      return false;
    }
    constexpr uint8_t kPatterns[] = {1, 2, 0, 0, 3, 7};
    for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
      if ((values_[0x60400 + 0x1000 * pipe] & (0xfu << 27)) != port.portSelect) {
        continue;
      }
      auto control = values_[0x60540 + 0x1000 * pipe];
      auto sent = (control >> 8) & 7;
      if ((control & (1u << 31)) && (sent < 6) && (kPatterns[sent] == pattern)) {
        return !rate || (rate <= sink.trainsRate);
      }
    }
    return false;
  }

  void train(Port &port) {
    if (!(port.sink.dpcd[0x102] & 0xf)) {
      return;
    }
    port.sink.equalized = false;
    if ((port.sink.dpcd[0x102] & 0xf) == 1) {
      port.sink.clockRecovered = false;
    }
  }

  uint8_t readDpcd(Port &port, uint32_t address) {
    auto &sink = port.sink;
    if ((address < 0x202) || (address > 0x207)) {
      return sink.dpcd[address];
    }
    auto lanes = sink.dpcd[0x101] & 0x1fu;
    auto pattern = static_cast<uint8_t>(sink.dpcd[0x102] & 0xf);
    if (pattern) {
      auto driven = true;
      for (unsigned lane = 0; lane < lanes; ++lane) {
        auto drive = sink.dpcd[0x103 + lane];
        driven = driven && ((drive & 3) >= sink.needsSwing) &&
                 ((pattern == 1) || (((drive >> 3) & 3) >= sink.needsPreemphasis));
      }
      auto good = driven && sending(port, pattern);
      if (pattern == 1) {
        sink.clockRecovered = good;
      } else {
        sink.equalized = good && sink.clockRecovered && (lanes <= sink.trainsLanes);
      }
    }
    uint8_t bits = (sink.clockRecovered ? 1 : 0) | (sink.equalized ? 6 : 0);
    if (address <= 0x203) {
      auto first = 2 * (address - 0x202);
      auto trained = std::min<uint32_t>(lanes, sink.trainsLanes);
      return static_cast<uint8_t>(((first < trained) ? bits : 0) |
                                  ((first + 1 < trained) ? bits << 4 : 0));
    }
    if (address == 0x204) {
      return sink.equalized ? 1 : 0;
    }
    if (address == 0x205) {
      return 0;
    }
    auto wanted = static_cast<uint8_t>(sink.needsSwing | (sink.needsPreemphasis << 2));
    return static_cast<uint8_t>(wanted | (wanted << 4));
  }

  std::unordered_map<uint32_t, uint32_t> values_;
};
} // namespace desktop::intel_gpu::simulation
