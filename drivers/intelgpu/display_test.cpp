/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display arithmetic tests
 *   Desktop Drivers
 **********************************************************/
#include "cdclk.h"
#include "dmc.h"
#include "fbc.h"
#include "mode.h"
#include "phy.h"
#include "registers.h"
#include "watermarks.h"

#include <cstdio>
#include <cstring>
#include <optional>
#include <vector>

using namespace desktop;
using namespace desktop::intel_gpu;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

void checkValue(const char *what, uint32_t got, uint32_t wanted) {
  if (got != wanted) {
    printf("%s: %08x, wanted %08x\n", what, got, wanted);
    ++failures;
  }
}

// The XPS 13's panel's preferred timing, as its EDID gives it.
display::Timing panel() {
  display::Timing timing;
  timing.pixelClockKhz = 552930;
  timing.width = 2560;
  timing.height = 1600;
  timing.horizontalTotal = 2720;
  timing.verticalTotal = 1694;
  timing.horizontalSyncOffset = 48;
  timing.horizontalSyncWidth = 32;
  timing.verticalSyncOffset = 45;
  timing.verticalSyncWidth = 6;
  timing.horizontalSyncPositive = true;
  return timing;
}

// The panel's eDP 1.4 link rate table at DPCD 010h, from the laptop's DPCD.
const uint8_t kRateTable[16] = {0xa4, 0x1f, 0x30, 0x2a, 0x76, 0x2f, 0xbc, 0x34,
                                0x48, 0x3f, 0x60, 0x54, 0x78, 0x69, 0x00, 0x00};

void put32(std::vector<uint8_t> &bytes, size_t at, uint32_t value) {
  for (unsigned byte = 0; byte < 4; ++byte) {
    bytes[at + byte] = static_cast<uint8_t>(value >> (8 * byte));
  }
}
} // namespace

int main() {
  // The watermarks and buffer xe wrote for the panel's mode on the XPS 13, from the memory
  // latencies it read there, at the CD clock firmware left (288 MHz from a 614.4 MHz VCO).
  {
    watermarks::Memory memory{.latency01 = 0x009b0000,
                              .latency23 = 0x009b009b,
                              .latency45 = 0x009b009b,
                              .sagv = 0x0000000c,
                              .info = 0x00000442};
    watermarks::Picture picture{.pixelClockKhz = 552930, .horizontalTotal = 2720, .width = 2560};
    auto values = watermarks::compute(memory, picture);
    check("latencies",
          watermarks::latencies(memory) == std::array<uint32_t, 6>{6, 161, 161, 161, 161, 161});
    checkValue("level 0", values.plane[0], 0xa000802a);
    for (unsigned level = 1; level < watermarks::kLevels; ++level) {
      checkValue("levels 1 to 5", values.plane[level], 0x800842b5);
    }
    checkValue("transition", values.transition, 0x80000038);
    checkValue("SAGV", values.sagv, 0xa0010054);
    checkValue("SAGV transition", values.sagvTransition, 0x80000062);
    checkValue("plane buffer", values.buffer, 0x0f910000);
    checkValue("plane minimum buffer", values.minimumBuffer, 0x8030005e);
    checkValue("cursor buffer", values.cursorBuffer, 0x0fff0f92);
    // xe kept its cursor plane off in every capture, writing zeros, so the cursor's watermarks are
    // worked out by its rules: level 0 at the 6 us read latency is 2 lines of 3 blocks, the others
    // 33 lines at 161 us, the SAGV's 4 at 18 us. Every one fits the cursor's 110 blocks.
    checkValue("cursor level 0", values.cursor[0], 0x80008006);
    for (unsigned level = 1; level < watermarks::kLevels; ++level) {
      checkValue("cursor levels 1 to 5", values.cursor[level], 0x80084063);
    }
    checkValue("cursor transition", values.cursorTransition, 0x80000014);
    checkValue("cursor SAGV", values.cursorSagv, 0x8001000c);
    checkValue("cursor SAGV transition", values.cursorSagvTransition, 0x8000001a);
    checkValue("line time", values.linetime, 0x28);
    checkValue("package C latency", watermarks::packageLatency(memory, values.linetime), 0xa5);
    checkValue("variable refresh's package C latency", watermarks::packageLatency(memory, 0),
               0x1fff);
    auto bus = watermarks::bus(288'000, 614'400, 0);
    checkValue("DBUF", bus.dbuf, 0xc0450000);
    checkValue("MBUS", (0x1c024800 & ~bus.mbusMask) | bus.mbus, 0xc0024800);
    checkValue("DBOX", bus.dbox, 0x01030a4c);
    // What xe wrote as it turned the panel off.
    bus = watermarks::bus(288'000, 614'400, std::nullopt);
    checkValue("DBUF while dark", bus.dbuf, 0xc0420000);
    checkValue("MBUS while dark", (0xc0024800 & ~bus.mbusMask) | bus.mbus, 0x1c024800);

    // What xe wrote for the same mode with Hyprland's Tile4 framebuffer on the plane.
    picture.tiled = true;
    values = watermarks::compute(memory, picture);
    checkValue("Tile4 level 0", values.plane[0], 0xa0010050);
    for (unsigned level = 1; level < watermarks::kLevels; ++level) {
      checkValue("Tile4 levels 1 to 5", values.plane[level], 0x80084294);
    }
    checkValue("Tile4 transition", values.transition, 0x800000af);
    checkValue("Tile4 SAGV", values.sagv, 0xa0010050);
    checkValue("Tile4 SAGV transition", values.sagvTransition, 0x800000af);
    checkValue("Tile4 plane buffer", values.buffer, 0x0f910000);
    checkValue("Tile4 plane minimum buffer", values.minimumBuffer, 0x80a100a1);
    checkValue("Tile4 cursor buffer", values.cursorBuffer, 0x0fff0f92);
    checkValue("Tile4 cursor level 0", values.cursor[0], 0x80008006);
  }

  // How the pipes share the display buffer and the MBUS (adlp_allowed_dbufs,
  // intel_crtc_dbuf_weights).
  {
    using watermarks::Share;
    using watermarks::shares;
    check("A alone has it all", shares<3>({2560, 0, 0})[0] == Share{0, 4096, true});
    check("and B", shares<3>({0, 3840, 0})[1] == Share{0, 4096, true});
    check("C alone has the second half", shares<3>({0, 0, 3840})[2] == Share{0, 2048, true});
    auto two = shares<3>({2560, 3840, 0});
    check("A and B have a half each",
          (two[0] == Share{0, 2048, false}) && (two[1] == Share{0, 2048, false}));
    auto three = shares<3>({2560, 3840, 1920});
    check("B and C share theirs by width", (three[0] == Share{0, 2048, false}) &&
                                               (three[1] == Share{0, 1365, false}) &&
                                               (three[2] == Share{1365, 683, false}));
    check("joined for A or B alone",
          (watermarks::joinedPipe(0b001) == 0u) && (watermarks::joinedPipe(0b010) == 1u));
    check("and for nothing else", !watermarks::joinedPipe(0) && !watermarks::joinedPipe(0b100) &&
                                      !watermarks::joinedPipe(0b011) &&
                                      !watermarks::joinedPipe(0b111));

    // Three pipes at the core clock a 594 MHz picture needs: every plane has level 0 in its share.
    watermarks::Memory memory{.latency01 = 0x009b0000,
                              .latency23 = 0x009b009b,
                              .latency45 = 0x009b009b,
                              .sagv = 0x0000000c,
                              .info = 0x00000442};
    const watermarks::Picture pictures[] = {
        {552'930, 2720, 2560, true}, {594'000, 4400, 3840, true}, {148'500, 2200, 1920, true}};
    for (unsigned pipe = 0; pipe < 3; ++pipe) {
      auto values = watermarks::compute(memory, pictures[pipe], three[pipe]);
      check("level 0 fits a share", values.plane[0] >> 31);
      checkValue("a share's start", values.buffer & 0xfff, three[pipe].start);
      checkValue("a share's end", values.cursorBuffer >> 16,
                 three[pipe].start + three[pipe].size - 1);
      checkValue("the cursor after the plane", values.cursorBuffer & 0xfff,
                 (values.buffer >> 16) + 1);
    }
  }

  // The core clock (xe3lpd_cdclk_table), and the way from one to another.
  {
    using cdclk::Setting;
    check("the slowest", cdclk::atLeast(0) == Setting{16, 0xaaaa});
    checkValue("in kHz", cdclk::atLeast(0)->khz(), 153'600);
    check("firmware's on the XPS 13", cdclk::atLeast(280'000) == Setting{16, 0xfffe});
    checkValue("which is", Setting{16, 0xfffe}.khz(), 288'000);
    check("for 594 MHz", cdclk::atLeast(cdclk::forPixelClock(594'000)) == Setting{16, 0xffff});
    check("past the slowest PLL", cdclk::atLeast(307'201) == Setting{17, 0xffff});
    checkValue("the fastest", cdclk::atLeast(480'000)->khz(), 480'000);
    check("and none past it", !cdclk::atLeast(480'001));
    check("nothing to change", cdclk::steps({16, 0xfffe}, {16, 0xfffe}).empty());
    check("the waveform before a faster PLL", cdclk::steps({16, 0xfffe}, {20, 0xffff}) ==
                                                  std::vector<Setting>{{16, 0xffff}, {20, 0xffff}});
    check("and after a slower one", cdclk::steps({20, 0xffff}, {16, 0xfffe}) ==
                                        std::vector<Setting>{{16, 0xffff}, {16, 0xfffe}});
  }

  // Where the blocks of the other pipes' registers are, as Linux's headers give them.
  {
    struct {
      uint32_t first;
      uint32_t second;
      uint32_t third;
    } const kRegisters[] = {{reg::kTranscoderHtotal, 0x61000, 0x62000},
                            {reg::kTranscoderConfiguration, 0x71008, 0x72008},
                            {reg::kPlaneSurface, 0x7119c, 0x7219c},
                            {reg::kScalerControl, 0x68980, 0x69180},
                            {reg::kGammaMode, 0x4ac80, 0x4b480},
                            {reg::kCscMode, 0x49128, 0x49228},
                            {reg::kDsc, 0x78200, 0x78400},
                            {0x5f190, 0x5f590, 0x5f990},
                            {reg::kLinetime, 0x45274, 0x45278},
                            {reg::kTranscoderClock, 0x46144, 0x46148},
                            {reg::kPipeInterruptMask, 0x44414, 0x44424}};
    for (const auto &[first, second, third] : kRegisters) {
      checkValue("pipe A's register", reg::onPipe(first, 0), first);
      checkValue("pipe B's", reg::onPipe(first, 1), second);
      checkValue("pipe C's", reg::onPipe(first, 2), third);
    }
  }

  // The link xe chose: at 30 bits a pixel only 5.4 Gbps on four lanes carries the mode, which is
  // index 6 of the panel's table; at 24, 4.32 Gbps, index 5, as the session's mode was lit.
  {
    auto rates = mode::sinkRates(kRateTable, 0x14);
    check("the panel's rates",
          rates == std::vector<uint32_t>{162000, 216000, 243000, 270000, 324000, 432000, 540000});
    auto link = mode::slowest(rates, true, 4, 0, 0, panel(), 30);
    check("30 bits a pixel",
          link && (link->rateKhz == 540000) && (link->lanes == 4) && (link->rateIndex == 6));
    link = mode::slowest(rates, true, 4, 0, 0, panel(), 24);
    check("24 bits a pixel",
          link && (link->rateKhz == 432000) && (link->lanes == 4) && (link->rateIndex == 5));
    check("a VBT limit below the need leaves no link",
          !mode::slowest(rates, true, 4, 432000, 0, panel(), 30));
    link = mode::slowest(rates, true, 4, 0, 1u << 6, panel(), 30);
    check("a rejected rate is skipped", !link);
    auto standard = mode::sinkRates({}, 0x14);
    check("without a table, the standard rates to HBR2",
          standard == std::vector<uint32_t>{162000, 270000, 540000});
    link = mode::slowest(standard, false, 4, 0, 0, panel(), 24);
    check("a link bandwidth instead of an index",
          link && !link->rateIndex && (link->bandwidth() == 0x14));
  }

  // M/N, timings and the timing generator, as xe wrote them for 30 bits at 5.4 Gbps.
  {
    mode::Link link{540000, 4, 6};
    auto ratios = mode::ratios(panel(), link, 30);
    checkValue("data M", ratios.dataM, 0x7adf94);
    checkValue("data N", ratios.dataN, 0x800000);
    checkValue("link M", ratios.linkM, 0x83109);
    checkValue("link N", ratios.linkN, 0x80000);
    auto session = mode::ratios(panel(), mode::Link{432000, 4, 5}, 24);
    check("the session's link M", session.linkM == 0x80000 * 552930ull / 432000);

    auto timings = mode::transcoder(panel());
    checkValue("HTOTAL", timings.htotal, 0x0a9f09ff);
    checkValue("HBLANK", timings.hblank, 0x0a9f09ff);
    checkValue("HSYNC", timings.hsync, 0x0a4f0a2f);
    checkValue("VTOTAL", timings.vtotal, 0x0000063f);
    checkValue("VBLANK", timings.vblank, 0x069d0000);
    checkValue("VSYNC", timings.vsync, 0x0672066c);
    checkValue("PIPESRC", timings.source, 0x09ff063f);
    checkValue("VRR VSYNC", timings.vrrVsync, 0x002b0031);

    auto fixed = mode::refresh(panel());
    checkValue("fixed VMIN", fixed.vmin, 0x69d);
    checkValue("fixed VMAX", fixed.vmax, 0x69d);
    checkValue("fixed flip line", fixed.flipline, 0x69d);
    checkValue("guardband", fixed.guardband, 93);
    auto variable = mode::refresh(panel(), 30);
    checkValue("variable VMAX at 30 Hz", variable.vmax, 0x1a77);
    checkValue("variable VMIN", variable.vmin, 0x69d);
    check("30 Hz at the slowest",
          (variable.minimumMillihertz >= 29'990) && (variable.minimumMillihertz <= 30'010));
  }

  // The C10 PHY's PLL for 5.4 Gbps without spread spectrum, as xe programmed it, and the drive
  // levels' table entries.
  {
    C10Pll pll{};
    check("5.4 Gbps has a PLL", c10Pll(540000, pll) != nullptr);
    const uint8_t wanted[20] = {0xf4, 0x00, 0xf8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
                                0x00, 0x00, 0xa0, 0x00, 0x00, 0x00, 0x84, 0x4f, 0xe5, 0x23};
    check("5.4 Gbps's PLL bytes", !std::memcmp(pll.pll.data(), wanted, sizeof(wanted)));
    check("its TX and common bytes", (pll.tx == 0x10) && (pll.cmn == 0x21));
    check("no PLL for 1 Gbps", c10Pll(100000, pll) == nullptr);
    check("swing 0, pre-emphasis 0", driveLevel(0x00) == 0);
    check("swing 1, pre-emphasis 0", driveLevel(0x01) == 4);
    check("swing 1, pre-emphasis 2", driveLevel(0x01 | (2 << kPreemphasisShift)) == 6);
    check("swing 3", driveLevel(0x03 | kSwingMaxReached) == 9);
  }

  // A DMC file laid out as xe3lpd_3002_dmc.bin is: a main image and a pipe image whose event
  // controls are disabled as they load.
  {
    std::vector<uint8_t> file(128 + 400 + 2 * (256 + 16), 0);
    put32(file, 0x04, 32);
    put32(file, 0x58, 0x0002001f);
    auto package = 128;
    file[package] = 100;
    file[package + 1] = 2;
    put32(file, package + 0x0c, 2);
    auto images = 128 + 400;
    for (unsigned entry = 0; entry < 2; ++entry) {
      auto info = package + 0x10 + entry * 12;
      file[info + 1] = static_cast<uint8_t>(entry);
      file[info + 2] = '*';
      file[info + 3] = '*';
      put32(file, info + 4, entry * (256 + 16) / 4);
      auto header = images + entry * (256 + 16);
      file[header + 4] = 64;
      file[header + 5] = 3;
      put32(file, header + 0x0c, 4);
      put32(file, header + 0x14, entry ? 0x90000 : 0x80000);
      put32(file, header + 0x5c, 2);
      put32(file, header + 0x60, entry ? 0x5f074 : 0x8f074);
      put32(file, header + 0xb0, 0x86fc0);
      put32(file, header + 0x64, entry ? 0x5f03c : 0x8f034);
      put32(file, header + 0xb4, 0xc003b400);
      put32(file, header + 256, 0x0f004040);
    }
    std::string failure;
    auto firmware = dmc::parse(file, failure);
    check("the DMC file parses", firmware.has_value());
    if (firmware) {
      check("its version", firmware->version == 0x0002001f);
      const auto &main = firmware->images[dmc::kMain];
      check("the main image", main.present && (main.start == 0x80000) &&
                                  (main.program.size() == 4) && (main.program[0] == 0x0f004040));
      check("the main image's event control as the file gives it",
            (main.registers.size() == 2) && (main.registers[1].second == 0xc003b400));
      const auto &pipe = firmware->images[1];
      check("pipe A's event control disabled",
            pipe.present && (pipe.registers[1].second == 0x80030100));
    }
    auto broken = file;
    put32(broken, images + 0x14, 0x70000);
    check("a main program outside its memory is refused", !dmc::parse(broken, failure));
  }

  {
    // Frame buffer compression's CFB for the panel's surfaces, in what the driver leaves of the
    // laptop's 56 MB of stolen memory after two surfaces and the cursor's pictures. The stride
    // is Linux's for 2560 pixels: 10240 bytes raised to Wa_16011863758's 10752.
    constexpr uint32_t kLeft = 56 * 1024 * 1024 - 2 * 16'384'000 - 2 * 256 * 256 * 4;
    checkValue("the CFB's stride", fbc::cfbStride(2560, 10240), 10752);
    auto layout = fbc::layout(2560, 1600, 10240, kLeft);
    check("the panel's CFB fits", layout.has_value());
    if (layout) {
      checkValue("its limit", layout->limit, 1);
      checkValue("its stride override", layout->strideOverride, 672);
      checkValue("its size", layout->bytes, 1600 * 10752);
    }
    auto smaller = fbc::layout(2560, 1600, 10240, 10u << 20);
    check("a smaller CFB compresses 2:1", smaller && (smaller->limit == 2) &&
                                              (smaller->strideOverride == 336) &&
                                              (smaller->bytes == 1600 * 10752 / 2));
    auto smallest = fbc::layout(2560, 1600, 10240, 5u << 20);
    check("a smaller one again 4:1",
          smallest && (smallest->limit == 4) && (smallest->strideOverride == 168));
    check("one too small is refused", !fbc::layout(2560, 1600, 10240, 4u << 20));
    auto wide = fbc::layout(2560, 1600, 11264, kLeft);
    check("a wider stride than the CFB's needs no override",
          wide && (wide->strideOverride == 0) && (wide->bytes == 1600 * 11264));
  }

  if (failures) {
    printf("%d Intel display check(s) failed.\n", failures);
    return 1;
  }
  return 0;
}
