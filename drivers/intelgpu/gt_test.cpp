/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel GT host test
 *   Desktop Drivers
 **********************************************************/
#include "capture.h"
#include "gt_registers.h"
#include "gt_setup.h"
#include "guc_abi.h"
#include "guc_firmware.h"
#include "lrc.h"
#include "ppgtt.h"
#include "queries.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <drm-uapi/xe_drm.h>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

// The GT's arithmetic, checked against what Linux 7.2.15's xe wrote on the XPS 13 when it bound the
// GPU on 2026-11-29 (intel-gpu-capture-20261129-200419's probe trace and debugfs): the PAT, the
// GuC's parameters for the addresses xe chose, and its messages; what xe's rules (as of 7.4-rc5)
// make of the laptop's fuses: its engines, the save-restore and context lists, given what xe read
// before each write, the steering, the GuC's workarounds and power gating; the engines'
// interrupts, idle delays and MOCS; and the vendored GuC firmware's header. The GuC's capture lists
// and output follow xe's source and its ABI header, having no capture from the laptop.
using namespace desktop::intel_gpu;

namespace {
int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

template <typename T> void equal(T actual, T expected, const char *what) {
  if (actual != expected) {
    std::fprintf(stderr, "FAIL: %s: %llx, expected %llx\n", what,
                 static_cast<unsigned long long>(actual),
                 static_cast<unsigned long long>(expected));
    ++failures;
  }
}

void same(const std::string &actual, const std::string &expected, const char *what) {
  if (actual != expected) {
    std::fprintf(stderr, "FAIL: %s: \"%s\", expected \"%s\"\n", what, actual.c_str(),
                 expected.c_str());
    ++failures;
  }
}

// The PAT's entries in the order xe wrote them, 0x4800 through 0x48a4, then the ATS entry.
void testPat() {
  constexpr std::array<uint32_t, 32> kWritten = {
      0xc,   0xe,   0xf,  0x3c,  0x32,  0x3e,  0x41c, 0x33,  0x30, 0x20c, 0x230,
      0x61c, 0x23c, 0x0,  0x200, 0x614, 0x20e, 0x0,   0x0,   0x0,  0x4c,  0x24c,
      0x4e,  0x4f,  0x8c, 0x28c, 0x8e,  0x8f,  0xcc,  0x2cc, 0xce, 0xcf};
  for (unsigned index = 0; index < kWritten.size(); ++index) {
    equal(gt::kPat[index], kWritten[index], "PAT entry");
  }
  equal(gt::kPatAtsValue, uint32_t{0xf}, "PAT ATS entry");
  equal(gt::patIndex(7), uint32_t{0x481c}, "PAT index 7's register");
  equal(gt::patIndex(8), uint32_t{0x4848}, "PAT index 8's register");
  equal(gt::patIndex(31), uint32_t{0x48a4}, "PAT index 31's register");
}

// What the XPS 13's GTs reported: graphics 30.03 A1 with two DSS, one compute engine, one L3 node
// of two banks; media 30.02 A0 with VCS0 and VECS0.
gt::Facts primaryFacts() {
  return {.version = 3003,
          .revision = 1,
          .geometryDss = {3, 0, 0},
          .computeDss = {3, 0, 0},
          .fuse3 = 0x100f0,
          .fuse4 = 0x11231,
          .l3BankEnable = 3,
          .dssPerGroup = 2};
}
gt::Facts mediaFacts() {
  return {.media = true, .version = 3002, .revision = 0, .mediaFuse = 0x10001};
}

// xe's SOFT_SCRATCH writes: the log at 0xa5a000 and the ADS at 0xb6f000 on GT0, the log at
// 0x1e13000 and the ADS at 0x1f28000 on GT1, device fd80 revision 1. The minimal loads' are from
// the probe trace; the full loads' from xe_guc_init_post_hwconfig's log in the same capture.
void testParameters() {
  auto primarySetup = gt::setUp(primaryFacts());
  auto mediaSetup = gt::setUp(mediaFacts());
  GucParameters primary{.logAddress = 0xa5a000,
                        .adsAddress = 0xb6f000,
                        .deviceId = 0xfd80,
                        .revision = 1,
                        .workarounds = gt::gucWorkarounds(primaryFacts(), primarySetup)};
  auto minimal = primary.values();
  constexpr std::array<uint32_t, 6> kMinimal = {0x00a5a3f7, 0, 0, 0x40, 0x16de, 0xfd800001};
  for (unsigned index = 0; index < kMinimal.size(); ++index) {
    equal(minimal[index], kMinimal[index], "GT0's minimal parameter");
  }
  for (unsigned index = kMinimal.size(); index < minimal.size(); ++index) {
    equal(minimal[index], uint32_t{0}, "an unused parameter");
  }
  primary.full = true;
  auto full = primary.values();
  equal(full[guc::kParameterWorkarounds], uint32_t{0x800}, "GT0's full workarounds");
  equal(full[guc::kParameterFeatures], uint32_t{0x14}, "GT0's full features");

  GucParameters media{.logAddress = 0x1e13000,
                      .adsAddress = 0x1f28000,
                      .deviceId = 0xfd80,
                      .revision = 1,
                      .full = true,
                      .workarounds = gt::gucWorkarounds(mediaFacts(), mediaSetup)};
  auto values = media.values();
  equal(values[guc::kParameterLog], uint32_t{0x01e133f7}, "GT1's log parameter");
  equal(values[guc::kParameterWorkarounds], uint32_t{0}, "GT1's workarounds");
  equal(values[guc::kParameterFeatures], uint32_t{0x14}, "GT1's features");
  equal(values[guc::kParameterAds], uint32_t{0x3e50}, "GT1's ADS parameter");
  media.logVerbosity = 2;
  equal(media.values()[guc::kParameterDebug], uint32_t{2}, "the verbose log's level");
}

// The capture lists as xe's guc_capture_getlist writes them for graphics 30, and the GuC's output
// as guc_capture_extract_reglists reads it, laid out as its ABI header describes.
void testCapture() {
  equal(capture::captureClass(gt::kClassRender), capture::kClassRenderCompute, "render's class");
  equal(capture::captureClass(gt::kClassCompute), capture::kClassRenderCompute, "compute's class");
  equal(capture::captureClass(gt::kClassVideoDecode), capture::kClassVideo, "decode's class");
  equal(capture::captureClass(gt::kClassVideoEnhance), capture::kClassVideoEnhance,
        "enhancement's class");
  equal(capture::captureClass(gt::kClassCopy), capture::kClassBlitter, "copy's class");
  equal(capture::list(capture::kTypeGlobal, 0).size(), size_t{1}, "the global list");
  equal(capture::list(capture::kTypeClass, capture::kClassRenderCompute).size(), size_t{1},
        "the render and compute class list");
  equal(capture::list(capture::kTypeClass, capture::kClassVideoEnhance).size(), size_t{4},
        "the enhancement class list");
  check(capture::list(capture::kTypeClass, capture::kClassVideo).empty(), "no decode class list");
  check(capture::list(capture::kTypeClass, capture::kClassBlitter).empty(), "no copy class list");
  for (unsigned klass = 0; klass < capture::kClasses; ++klass) {
    equal(capture::list(capture::kTypeInstance, klass).size(), size_t{27}, "an instance list");
  }
  auto global = capture::encode(capture::list(capture::kTypeGlobal, 0));
  check(global == std::vector<uint32_t>{1, 0xa188, 0xdeadf00d, 0, 0}, "the encoded global list");
  auto instance = capture::encode(capture::list(capture::kTypeInstance, capture::kClassVideo));
  equal(instance.size(), size_t{1 + 27 * 4}, "the encoded instance list's length");
  equal(instance[1 + 15 * 4], uint32_t{0x74}, "ACTHD's low half");
  equal(instance[1 + 16 * 4], uint32_t{0x5c}, "ACTHD's high half");

  // A group of three captures, then a fourth of a type past the instance one, written so the
  // second capture straddles the ring's end.
  std::vector<uint32_t> stream = {
      0,         3, // full, three captures
      0,         0,
      ~0u,       ~0u,
      1,         0xa188,
      0x10001,   0,
      0, // global: FORCEWAKE_GT
      0,         1 | (0 << 4),
      ~0u,       ~0u,
      1,         0x14800,
      0x8,       0,
      0, // render and compute class
      0,         2 | (0 << 4) | (0 << 8),
      0x1234000, 7,
      4, // rcs0, context 7
      0x74,      0x4a0c8,
      0,         0,
      0x5c,      0x1,
      0,         0, // ACTHD
      0x68,      0x7a000004,
      0,         0,
      0x999,     0x5,
      0,         0, // IPEHR, an unnamed register
  };
  std::vector<uint32_t> skipped = {0, (1u << 8) | 1, 0, 3, ~0u, ~0u, 1, 0x1, 0x2, 0, 0};
  auto all = stream;
  all.insert(all.end(), skipped.begin(), skipped.end());
  std::vector<uint8_t> ring(256);
  uint32_t start = 200;
  for (size_t index = 0; index < all.size(); ++index) {
    auto at = (start + index * 4) % ring.size();
    std::memcpy(ring.data() + at, &all[index], 4);
  }
  auto end = static_cast<uint32_t>((start + all.size() * 4) % ring.size());
  auto groups = capture::parse(ring, start, end);
  equal(groups.size(), size_t{2}, "the captured groups");
  if (groups.size() == 2) {
    check(!groups[0].partial && groups[1].partial, "which groups are partial");
    equal(groups[0].captures.size(), size_t{3}, "the first group's captures");
    check(groups[1].captures.empty(), "the capture of an unknown type is skipped");
  }
  if (!groups.empty() && (groups[0].captures.size() == 3)) {
    const auto &rcs = groups[0].captures[2];
    equal(rcs.type, capture::kTypeInstance, "the instance capture's type");
    equal(rcs.gucId, uint32_t{7}, "the reset context");
    equal(rcs.lrca, uint32_t{0x1234000}, "the reset context's LRCA");
    same(capture::describe(groups[0].captures[0]), "FORCEWAKE_GT 0x00010001", "the global capture");
    same(capture::describe(groups[0].captures[1]), "RCU_MODE 0x00000008", "the class capture");
    same(capture::describe(rcs), "ACTHD 0x000000010004a0c8, IPEHR 0x7a000004, 0x999 0x00000005",
         "the instance capture");
  }
  // A group cut short is left for the next read.
  auto cut = static_cast<uint32_t>((start + (stream.size() - 2) * 4) % ring.size());
  check(capture::parse(ring, start, cut).empty(), "a group cut short");
  check(capture::parse(ring, start, start).empty(), "an empty buffer");
}

// The first dwords of the messages xe sent through VF_SW_FLAG.
void testMessages() {
  equal(guc::request(guc::kActionGetHwconfig), uint32_t{0x4100}, "GET_HWCONFIG");
  equal(guc::request(guc::kActionSelfConfig), uint32_t{0x508}, "SELF_CFG");
  equal(guc::request(guc::kActionControlCtb), uint32_t{0x4509}, "CONTROL_CTB");
  equal(guc::klv(guc::kKeyH2gCtbDescriptor, 2), uint32_t{0x9030002}, "H2G descriptor KLV");
  equal(guc::klv(guc::kKeyH2gCtbSize, 1), uint32_t{0x9040001}, "H2G size KLV");
  equal(guc::klv(guc::kKeyG2hCtbSize, 1), uint32_t{0x9070001}, "G2H size KLV");
  // The answers: GET_HWCONFIG's size and a counted KLV.
  equal(guc::hxgType(0xf0000240), guc::kTypeSuccess, "a success's type");
  equal(guc::hxgOrigin(0xf0000240), guc::kOriginGuc, "an answer's origin");
  equal(guc::hxgData0(0xf0000240), uint32_t{0x240}, "GET_HWCONFIG's size");
  equal(guc::hxgData0(0xf0000001), uint32_t{1}, "SELF_CFG's count");
}

// GUC_STATUS as xe read it once the GuC was ready, and the frequencies around the load.
void testStatus() {
  equal(gt::gucUkernel(0x8002f034), guc::kLoadReady, "a ready microkernel");
  equal(gt::gucBootrom(0x8002f034), 0x1au, "the boot ROM's production key");
  equal(gt::rp0(0x60096), 0x96u, "GT0's RP0");
  equal(gt::ratioMhz(0x96), 2500u, "GT0's RP0 in MHz");
  equal(gt::requestRatio(0x96), uint32_t{0x4b000000}, "GT0's request");
  equal(gt::ratioMhz(gt::rp0(0x60048)), 1200u, "GT1's RP0 in MHz");
  equal(gt::requestRatio(0x48), uint32_t{0x24000000}, "GT1's request");
  equal(gt::maskedEnable(gt::kDmaUosMove | gt::kDmaStart), uint32_t{0x110011}, "DMA start");
  equal(gt::maskedDisable(gt::kDmaUosMove), uint32_t{0x100000}, "DMA's move off");
  equal(gt::kGucEnableReadCacheLogic | gt::kGucEnableReadCacheForSram |
            gt::kGucEnableReadCacheForWopcm | gt::kGucEnableMiaClockGating | gt::gucMocsIndex(3),
        uint32_t{0x3008602}, "GUC_SHIM_CONTROL");
}

void testFirmware() {
  std::ifstream file(GUC_FIRMWARE, std::ios::binary);
  check(static_cast<bool>(file), "the vendored GuC firmware opens");
  std::string why;
  auto firmware = GucFirmware::parse({std::istreambuf_iterator<char>(file), {}}, why);
  if (!firmware) {
    std::fprintf(stderr, "FAIL: the vendored GuC firmware: %s\n", why.c_str());
    ++failures;
    return;
  }
  equal(firmware->version, uint32_t{0x465300}, "the firmware's version (70.83.0)");
  equal(firmware->signatureSize, uint32_t{384}, "the signature's size");
  equal(firmware->privateDataSize, uint32_t{0x900000}, "the private data's size");
  equal(firmware->transferSize(), uint32_t{128 + firmware->codeSize}, "the DMA's size");
  check(firmware->bytes.size() >= firmware->signatureOffset() + firmware->signatureSize,
        "the signature is inside the file");

  // A file the size check refuses.
  std::vector<uint8_t> shortFile(firmware->bytes.begin(), firmware->bytes.begin() + 4096);
  check(!GucFirmware::parse(shortFile, why), "a truncated firmware is refused");
}

// The vendored HuC, as xe's huc_info described it on the XPS 13: release 10.3.3, 648512 bytes of
// code and a 384-byte signature.
void testHucFirmware() {
  std::ifstream file(HUC_FIRMWARE, std::ios::binary);
  check(static_cast<bool>(file), "the vendored HuC firmware opens");
  std::string why;
  auto firmware = HucFirmware::parse({std::istreambuf_iterator<char>(file), {}}, why);
  if (!firmware) {
    std::fprintf(stderr, "FAIL: the vendored HuC firmware: %s\n", why.c_str());
    ++failures;
    return;
  }
  check((firmware->major == 10) && (firmware->minor == 3) && (firmware->patch == 3),
        "the HuC's version (10.3.3)");
  equal(firmware->codeSize, uint32_t{648512}, "the HuC's code size");
  equal(firmware->signatureSize, uint32_t{384}, "the HuC's signature size");
  equal(firmware->cssOffset, uint32_t{0x680}, "where the HuC's code starts");
  equal(gt::maskedEnable(gt::kDmaHucKernel | gt::kDmaStart), uint32_t{0x2010201},
        "the HuC's DMA start");

  std::vector<uint8_t> shortFile(firmware->bytes.begin(), firmware->bytes.begin() + 4096);
  check(!HucFirmware::parse(shortFile, why), "a truncated HuC is refused");
  auto unmarked = firmware->bytes;
  unmarked[0] = 0;
  check(!HucFirmware::parse(unmarked, why), "a HuC without its directory is refused");
}

void testAds() {
  AdsLayout layout(0x900000);
  equal(layout.registerLists, size_t{sizeof(guc::AdsBlob)}, "the register lists' offset");
  check(!(layout.goldenContexts & 0xfff) && !(layout.workaroundKlvs & 0xfff) &&
            !(layout.captureLists & 0xfff) && !(layout.privateData & 0xfff),
        "the ADS's parts start on pages");
  check(layout.goldenContexts >= layout.registerLists + AdsLayout::kRegisterLists,
        "the register lists fit");
  equal(layout.size, layout.privateData + 0x900000, "the ADS's size");
}

// One save-restore write from the trace: the register, what xe read first (where it read), and
// what it wrote.
struct Written {
  uint32_t reg;
  uint32_t read;
  uint32_t written;
};

void checkSettings(std::span<const gt::Setting> settings, std::span<const Written> written,
                   const char *what) {
  if (settings.size() != written.size()) {
    std::fprintf(stderr, "FAIL: %s: %zu settings, %zu writes\n", what, settings.size(),
                 written.size());
    ++failures;
    return;
  }
  for (size_t index = 0; index < settings.size(); ++index) {
    equal(settings[index].reg, written[index].reg, what);
    equal(settings[index].value(written[index].read), written[index].written, what);
  }
}

// The names of a setup's engines, in order.
std::string names(const gt::Setup &setup) {
  std::string names;
  for (const auto &engine : setup.engines) {
    names += std::string(names.empty() ? "" : " ") + engine.name;
  }
  return names;
}

void checkNames(const gt::Setup &setup, const char *expected, const char *what) {
  auto actual = names(setup);
  if (actual != expected) {
    std::fprintf(stderr, "FAIL: %s: %s, expected %s\n", what, actual.c_str(), expected);
    ++failures;
  }
}

void checkEngine(const gt::Setup &setup, unsigned engineClass, unsigned instance,
                 std::span<const Written> written, const char *what) {
  auto *engine = setup.find(engineClass, instance);
  check(engine, what);
  if (engine) {
    checkSettings(engine->settings, written, what);
  }
}

// The lists are xe 7.2.15's debugfs dump with what 7.4's rules add to it: RING_PSMI_CTL (0x50 from
// each engine's base) for Wa_16023105232 on every engine, and FF_SLICE_CS_CHICKEN1 (0x20e0) on
// rcs0 for FtrPerCtxtPreemptionGranularityControl.
void testSettings() {
  auto primary = gt::setUp(primaryFacts());
  auto media = gt::setUp(mediaFacts());
  check(primary.problem.empty() && media.problem.empty(), "the laptop's GTs are set up");
  checkNames(primary, "rcs0 bcs0 bcs8 ccs0", "GT0's engines");
  // gsccs0 needs the GSC's firmware, which the driver does not load.
  checkNames(media, "vcs0 vecs0", "GT1's engines");

  constexpr Written kPrimaryGt[] = {{0x4148, 0xf, 0x0},
                                    {0x8828, 0x800000, 0x800000},
                                    {0xb104, 0x8004440, 0x8104440},
                                    {0xb108, 0x20200000, 0x30200000},
                                    {0xb158, 0x1ff, 0x7f},
                                    {0xc50c, 0x10000, 0x10002}};
  checkSettings(primary.settings, kPrimaryGt, "GT0's save-restore list");
  constexpr Written kMediaGt[] = {{0x4148, 0xf, 0x0},
                                  {0x82a8, 0x800000, 0x800000},
                                  {0xb604, 0x8004440, 0x8104440},
                                  {0xb608, 0x20200000, 0x30200000},
                                  {0xb658, 0x1ff, 0x7f},
                                  {0xc50c, 0x10000, 0x10002},
                                  {0x1c3f10, 0x0, 0x400000},
                                  {0x1c3f1c, 0x0, 0x8}};
  checkSettings(media.settings, kMediaGt, "GT1's save-restore list");

  constexpr Written kRcs0[] = {
      {0x2050, 0, 0x10001000}, {0x2098, 0, 0xffffffff}, {0x20c4, 0, 0x3f7e0306},
      {0x20d4, 0, 0x800080},   {0x20e0, 0, 0x40004000}, {0x229c, 0, 0x80008},
      {0x24d0, 0, 0x6210},     {0x24d4, 0, 0x62a8},     {0x24d8, 0, 0x5000dafc},
      {0x24dc, 0, 0x5000db01}, {0x24e0, 0, 0x4000db1c}, {0xe194, 0, 0x400040},
      {0xe4c4, 0, 0x400040},   {0xe530, 0, 0x400},      {0xe5f4, 0, 0x10001000},
      {0x14800, 0, 0x10001}};
  constexpr Written kBcs8[] = {{0x3ee050, 0, 0x10001000},
                               {0x3ee098, 0, 0xffffffff},
                               {0x3ee0c4, 0, 0x3f7e0306},
                               {0x3ee0d4, 0, 0x800080},
                               {0x3ee29c, 0, 0x80008}};
  constexpr Written kCcs0[] = {{0x1a050, 0, 0x10001000}, {0x1a098, 0, 0xffffffff},
                               {0x1a0c4, 0, 0x3f7e0306}, {0x1a0d4, 0, 0x800080},
                               {0x1a29c, 0, 0x80008},    {0x1a4d0, 0, 0x5000dafc},
                               {0x1a4d4, 0, 0x5000db01}, {0x1a4d8, 0, 0x4000db1c}};
  constexpr Written kVcs0[] = {
      {0x1c0050, 0, 0x10001000}, {0x1c0098, 0, 0xffffffff}, {0x1c00c4, 0, 0x3f7e0306},
      {0x1c029c, 0, 0x80008},    {0x1c04d0, 0, 0x5039319c}, {0x1c04d4, 0, 0x503931a1},
      {0x1c04d8, 0, 0x403931d0}, {0x1c04dc, 0, 0x5039419c}, {0x1c04e0, 0, 0x503941a1},
      {0x1c04e4, 0, 0x403941d0}, {0x1c04e8, 0, 0x5039499c}, {0x1c04ec, 0, 0x503949a1},
      {0x1c04f0, 0, 0x403949d0}};
  constexpr Written kGsccs0[] = {{0x11a050, 0, 0x10001000},
                                 {0x11a098, 0, 0xffffffff},
                                 {0x11a0c4, 0, 0x3f7e0306},
                                 {0x11a29c, 0, 0x80008}};
  checkEngine(primary, gt::kClassRender, 0, kRcs0, "rcs0's list");
  checkEngine(primary, gt::kClassCopy, 8, kBcs8, "bcs8's list");
  checkEngine(primary, gt::kClassCompute, 0, kCcs0, "ccs0's list");
  checkEngine(media, gt::kClassVideoDecode, 0, kVcs0, "vcs0's list");
  // Each list in ascending order, as the GuC's register lists are kept.
  for (const auto *setup : {&primary, &media}) {
    for (const auto &engine : setup->engines) {
      for (size_t index = 1; index < engine.settings.size(); ++index) {
        check(engine.settings[index - 1].reg < engine.settings[index].reg,
              "an engine's list ascends");
      }
    }
  }

  // With the GSC's firmware, xe's dump had gsccs0 as well.
  auto withGsc = mediaFacts();
  withGsc.gscFirmware = true;
  auto gsc = gt::setUp(withGsc);
  checkNames(gsc, "vcs0 vecs0 gsccs0", "GT1's engines with the GSC's firmware");
  checkEngine(gsc, gt::kClassOther, 0, kGsccs0, "gsccs0's list");

  // rcs0's context: the registers xe's debugfs listed for its LRC, with Windower HW Filtering and
  // Wa_14024681466 merged into their registers.
  constexpr Written kRcs0Context[] = {
      {0x6208, 0, 0x200020}, {0x6210, 0x0, 0x10}, {0x7300, 0, 0x10201020}, {0x731c, 0, 0x20002000}};
  if (auto *rcs0 = primary.find(gt::kClassRender, 0)) {
    checkSettings(rcs0->contextSettings, kRcs0Context, "rcs0's context list");
  }

  // The status pages xe gave rcs0 and vcs0, at their engines' RING_HWS_PGA.
  if (!primary.engines.empty() && !media.engines.empty()) {
    equal(gt::ringHwsPga(primary.engines[0].base), uint32_t{0x2080}, "rcs0's RING_HWS_PGA");
    equal(gt::ringHwsPga(media.engines[0].base), uint32_t{0x1c0080}, "vcs0's RING_HWS_PGA");
  }
  equal(primary.powergates, uint32_t{0x1}, "GT0's power gating");
  equal(media.powergates, uint32_t{0x1a}, "GT1's power gating");
  equal(primary.mask(gt::kClassCopy), uint32_t{0x101}, "GT0's copy engines");
}

// What else the rules decide from the fuses: other engine sets, steering, refusals, and the
// GuC's workaround parameter and KLVs.
void testRules() {
  // GT_VEBOX_VDBOX_DISABLE names the engines present: VCS0 and VCS2, VECS1.
  auto media = mediaFacts();
  media.mediaFuse = 0x20005;
  auto twoDecoders = gt::setUp(media);
  checkNames(twoDecoders, "vcs0 vcs2 vecs1", "engines from the media fuse");
  if (auto *vcs2 = twoDecoders.find(gt::kClassVideoDecode, 2)) {
    equal(vcs2->logicalInstance, 1u, "vcs2's logical instance");
  }
  equal(twoDecoders.powergates, uint32_t{0x2 | 0x18 | 0x180}, "two decoders' power gating");
  // Wa_16021865536 and Wa_16021867713 for each decode engine.
  unsigned decoderSettings = 0;
  for (const auto &setting : twoDecoders.settings) {
    decoderSettings += (setting.reg == 0x1d3f10) || (setting.reg == 0x1d3f1c);
  }
  equal(decoderSettings, 2u, "vcs2's clock gating settings");

  // XEHP_FUSE4's compute enables: four CCS fix the slice mode.
  auto primary = primaryFacts();
  primary.fuse4 = 0xf1231;
  auto four = gt::setUp(primary);
  checkNames(four, "rcs0 bcs0 bcs8 ccs0 ccs1 ccs2 ccs3", "four compute engines");
  if (auto *rcs0 = four.find(gt::kClassRender, 0)) {
    for (const auto &setting : rcs0->settings) {
      if (setting.reg == 0x14800) {
        equal(setting.value(0), uint32_t{0x30003}, "RCU_MODE with fixed slices");
      }
    }
  }

  // Steering: the laptop's targets are all group 0, instance 0; a GT whose first DSS is the third
  // and whose L3 node is the second steers elsewhere.
  auto laptop = primaryFacts();
  for (uint32_t reg : {0xb158u, 0xb000u, 0xe194u, 0x1000u, 0x4194u}) {
    auto target = gt::steering(laptop, reg);
    check(!target.group && !target.instance, "the laptop steers to group 0, instance 0");
  }
  auto other = primaryFacts();
  other.geometryDss = {0xc, 0, 0};
  other.computeDss = {0, 0, 0};
  other.fuse3 = 0x20000;
  other.l3BankEnable = 0x6;
  auto dss = gt::steering(other, 0xe194);
  equal(dss.group, uint8_t{1}, "a DSS register's group");
  equal(dss.instance, uint8_t{0}, "a DSS register's instance");
  auto bank = gt::steering(other, 0xb158);
  equal(bank.group, uint8_t{8}, "an L3 bank register's group");
  equal(bank.instance, uint8_t{1}, "an L3 bank register's instance");
  auto node = gt::steering(other, 0xb000);
  equal(node.group, uint8_t{4}, "a node register's group");
  equal(node.instance, uint8_t{0}, "a node register's instance");
  // MCR settings carry their steering.
  auto steered = gt::setUp(other);
  for (const auto &setting : steered.settings) {
    if (setting.reg == 0xb158) {
      check(setting.mcr && (setting.group == 8) && (setting.instance == 1),
            "XEHP_L3SQCREG5 is steered to the first L3 bank");
    }
  }

  // Versions the rules were not ported for are refused.
  auto unknown = primaryFacts();
  unknown.version = 3005;
  check(!gt::setUp(unknown).problem.empty(), "graphics 30.05 is refused");

  // The GuC's workaround parameter: the dual queue where there are compute engines.
  equal(gt::gucWorkarounds(primaryFacts(), gt::setUp(primaryFacts())), uint32_t{0x800},
        "GT0's workaround parameter");
  equal(gt::gucWorkarounds(mediaFacts(), gt::setUp(mediaFacts())), uint32_t{0},
        "GT1's workaround parameter");
  check(gt::workaround(primaryFacts(), 16023105232) && gt::workaround(mediaFacts(), 16023105232),
        "Wa_16023105232 on both GTs");
  check(gt::workaround(primaryFacts(), 14025883347) && gt::workaround(mediaFacts(), 14025883347),
        "Wa_14025883347 on both GTs");

  // guc_waklv_init's KLVs on firmware 70.83.
  constexpr uint32_t kFirmware = 0x465300;
  const std::vector<uint32_t> kPrimaryKlvs = {0x90080001, 0xc40, 0x90090000, 0x900b0000,
                                              0x900e0000};
  const std::vector<uint32_t> kMediaKlvs = {0x900b0000, 0x900e0000};
  check(gt::workaroundKlvs(primaryFacts(), kFirmware) == kPrimaryKlvs, "GT0's workaround KLVs");
  check(gt::workaroundKlvs(mediaFacts(), kFirmware) == kMediaKlvs, "GT1's workaround KLVs");
  // Older firmware gets fewer.
  const std::vector<uint32_t> kOlderKlvs = {0x90080001, 0xc40, 0x90090000};
  check(gt::workaroundKlvs(primaryFacts(), 0x462b00) == kOlderKlvs, "GT0's KLVs on 70.43");

  // The media fuse is not inverted: the laptop's names VCS0 and VECS0 only.
  equal(gt::decodeEngines(mediaFacts()), uint32_t{1}, "the laptop's decode engines");
  equal(gt::enhanceEngines(mediaFacts()), uint32_t{1}, "the laptop's enhance engines");
  equal(gt::computeEngines(primaryFacts()), uint32_t{1}, "the laptop's compute engines");
}

void testEngines() {
  // RING_IDLEDLY read as 0 and RING_PWRCTX_MAXCNT as 0xa, with the 38.4 MHz crystal RPM_CONFIG0
  // reported: xe wrote 0xd ("idledly rcs0: set 5000 max=6400").
  auto timestamp = gt::timestampPicoseconds(0x80000014);
  equal(timestamp, uint32_t{52083}, "the timestamp's period");
  gt::IdleDelay delay{};
  check(gt::idleDelay(0, 0xa, timestamp, delay), "the idle delay needs setting");
  equal(delay.value, uint32_t{0xd}, "the idle delay");
  equal(delay.nanoseconds, uint32_t{5000}, "the idle delay in ns");
  equal(delay.maximum, uint32_t{6400}, "the idle wait");
  check(!gt::idleDelay(0xd, 0xa, timestamp, delay), "a set idle delay stays");

  constexpr std::array<uint32_t, 16> kMocs = {0xc,   0x10c, 0x130, 0x13c, 0x100, 0x100,
                                              0x100, 0x100, 0x100, 0x100, 0x100, 0x100,
                                              0x100, 0x100, 0x100, 0x100};
  check(gt::kMocs == kMocs, "the global MOCS");

  // xe_irq_enable_hwe's writes: user and flush interrupts per engine.
  constexpr uint32_t kCommon = gt::kUserInterrupt | gt::kFlushComplete;
  equal(gt::engine1(kCommon) | gt::engine0(kCommon), uint32_t{0x110011}, "an engine pair's enable");
  equal(~gt::engine1(kCommon), uint32_t{0xffeeffff}, "RCS0's mask");
  equal(~(gt::engine1(kCommon) | gt::engine0(kCommon)), uint32_t{0xffeeffee}, "a pair's mask");
  // guc_enable_irq's: the shared enable and the two GuCs' mask bits.
  equal(gt::engine1(gt::kGucToHost), uint32_t{0x80000000}, "the GuC's enable");
  equal(~0u & ~gt::engine0(gt::kGucToHost) & ~gt::engine1(gt::kGucToHost), uint32_t{0x7fff7fff},
        "both GuCs unmasked");

  equal(gt::contextSize(gt::kClassRender), size_t{16384}, "the render context");
  equal(gt::contextSize(gt::kClassCompute), size_t{12288}, "the compute context");
  equal(gt::contextSize(gt::kClassCopy), size_t{8192}, "a copy context");
  equal(gt::engineStateSize(gt::kClassRender), size_t{12288 - 384}, "render's engine state");
}

// A dword of a context image: its index from the register state's start, and its value.
struct Dword {
  unsigned index;
  uint32_t value;
};

// The MI_LOAD_REGISTER_IMM headers and register offsets of the default contexts xe's debugfs
// printed on the laptop (default_lrc_rcs and default_lrc_bcs), as far as xe's offsets tables
// reach; past them the hardware writes the rest when it saves a context.
constexpr Dword kRcsLayout[] = {
    {0x1, 0x1108101d}, {0x2, 0x2244},      {0x4, 0x2034},  {0x6, 0x2030},  {0x8, 0x2038},
    {0xa, 0x203c},     {0xc, 0x2168},      {0xe, 0x2140},  {0x10, 0x2110}, {0x12, 0x21c0},
    {0x14, 0x21c4},    {0x16, 0x21c8},     {0x18, 0x2180}, {0x1a, 0x22b4}, {0x1c, 0x2120},
    {0x1e, 0x2124},    {0x21, 0x11081011}, {0x22, 0x23a8}, {0x24, 0x23ac}, {0x26, 0x2108},
    {0x28, 0x2284},    {0x2a, 0x2280},     {0x2c, 0x227c}, {0x2e, 0x2278}, {0x30, 0x2274},
    {0x32, 0x2270},    {0x36, 0x11081003}, {0x37, 0x25a8}, {0x39, 0x25ac}, {0x41, 0x11080001},
    {0x42, 0x20c8}};
constexpr Dword kBcsLayout[] = {{0x41, 0x11081003}, {0x42, 0x22200}, {0x44, 0x22204}};
// Where each table ends, and with it what the empty image sets.
constexpr unsigned kXcsEnd = 0x34;
constexpr unsigned kRcsEnd = 0x44;
constexpr unsigned kBcsEnd = 0x46;

void checkLayout(unsigned engineClass, uint32_t base, std::span<const Dword> expected, unsigned end,
                 const char *what) {
  std::vector<uint32_t> registers((gt::contextSize(engineClass) - lrc::kStatusPageSize) / 4);
  lrc::emptyRegisters(engineClass, base, registers);
  std::vector<bool> named(end);
  for (const auto &dword : expected) {
    equal(registers[dword.index], dword.value, what);
    named[dword.index] = true;
  }
  for (unsigned index = 0; index < end; ++index) {
    if (!named[index] && (index != lrc::kContextControl)) {
      equal(registers[index], uint32_t{0}, what);
    }
  }
  equal(registers[lrc::kContextControl], uint32_t{0x90009}, what);
  equal(registers[end], lrc::kBatchBufferEnd | 1, what);
}

// The empty context images against the laptop's default ones; and a new context's ring, status
// page and workaround batch where xe placed them there (rcs0's ring at 0x01db9000, its workaround
// batch's pointer 0x01dc1001; vcs0's 0x036bf000 and 0x036c5001).
void testContexts() {
  // The tables share their start, so the compute and video engines' are the render one's first
  // part on their own base.
  std::vector<Dword> common;
  for (const auto &dword : kRcsLayout) {
    if (dword.index < kXcsEnd) {
      common.push_back(dword);
    }
  }
  auto rebased = [&](uint32_t base) {
    auto dwords = common;
    for (auto &dword : dwords) {
      if (dword.value < 0x10000000) {
        dword.value = dword.value - 0x2000 + base;
      }
    }
    return dwords;
  };
  checkLayout(gt::kClassRender, 0x2000, kRcsLayout, kRcsEnd, "rcs0's empty context");
  auto copy = rebased(0x22000);
  copy.insert(copy.end(), std::begin(kBcsLayout), std::end(kBcsLayout));
  checkLayout(gt::kClassCopy, 0x22000, copy, kBcsEnd, "bcs0's empty context");
  checkLayout(gt::kClassCompute, 0x1a000, rebased(0x1a000), kXcsEnd, "ccs0's empty context");
  checkLayout(gt::kClassVideoDecode, 0x1c0000, rebased(0x1c0000), kXcsEnd, "vcs0's empty context");
  checkLayout(gt::kClassVideoEnhance, 0x1c8000, rebased(0x1c8000), kXcsEnd,
              "vecs0's empty context");

  auto render = lrc::layout(gt::kClassRender);
  equal(render.statusPage, size_t{0x4000}, "a render context's status page");
  equal(render.workaroundBatch, size_t{0x8000}, "a render context's workaround batch");
  equal(render.size, size_t{0x9000}, "a render context's buffer");
  equal(lrc::layout(gt::kClassVideoDecode).workaroundBatch, size_t{0x6000},
        "a decode context's workaround batch");
  std::vector<uint32_t> registers((gt::contextSize(gt::kClassRender) - lrc::kStatusPageSize) / 4);
  lrc::emptyRegisters(gt::kClassRender, 0x2000, registers);
  lrc::initRegisters(registers, 0x01db9000, 0x01db9000 + render.workaroundBatch);
  equal(registers[lrc::kRingStart], uint32_t{0x01db9000}, "rcs0's ring");
  equal(registers[lrc::kRingControl], uint32_t{0x3001}, "rcs0's ring control");
  equal(registers[lrc::kBatchPerContextPointer], uint32_t{0x01dc1001},
        "rcs0's workaround batch pointer");
  equal(0x036bf000 + static_cast<uint32_t>(lrc::layout(gt::kClassVideoDecode).workaroundBatch) | 1,
        uint32_t{0x036c5001}, "vcs0's workaround batch pointer");
  equal(lrc::descriptor(0x01dbd000), uint64_t{0x01dbd019}, "a kernel context's descriptor");

  const std::vector<uint32_t> kWorkarounds = {
      0x12480002, 0x8c, 0x1000, 0, 0x10400002, 0x2000, 0, 1, 0x10400002, 0x2004, 0, 0, 0x05000000};
  check(lrc::workaroundBatch(0x1000, 0x2000, 0x2004) == kWorkarounds,
        "the utilization workaround batch");

  // Each class's job: the timestamp recorded first, the batch started from the GGTT, the user
  // interrupt last, and no more than MAX_JOB_SIZE_DW.
  lrc::Job job{.batch = 0x5000,
               .seqno = 7,
               .seqnoAddress = 0x6000,
               .startSeqnoAddress = 0x6008,
               .jobTimestampAddress = 0x7200,
               .endTimestampAddress = 0x6010};
  constexpr std::pair<unsigned, size_t> kLengths[] = {{gt::kClassRender, 39},
                                                      {gt::kClassCompute, 39},
                                                      {gt::kClassCopy, 27},
                                                      {gt::kClassVideoDecode, 29},
                                                      {gt::kClassVideoEnhance, 29}};
  for (auto [engineClass, length] : kLengths) {
    auto dwords = lrc::emitJob(engineClass, job);
    equal(dwords.size(), length, "a job's length");
    check(dwords.size() <= 74, "a job fits MAX_JOB_SIZE_DW");
    equal(dwords[0], uint32_t{0x12480002}, "a job's timestamp copy");
    auto start = std::find(dwords.begin(), dwords.end(), uint32_t{0x18800001});
    check((start != dwords.end()) && (start[1] == 0x5000) && (start[2] == 0),
          "a job starts its batch from the GGTT");
    check(dwords.size() >= 3 && dwords[dwords.size() - 3] == 0x01000000 &&
              dwords[dwords.size() - 2] == 0x04000001 && dwords.back() == 0x02800000,
          "a job ends with the user interrupt");
  }
  // Render's end of job: the context's timestamp stored once the cache flush's CS stall is done,
  // then the seqno written by a PIPE_CONTROL with a CS stall.
  auto renderJob = lrc::emitJob(gt::kClassRender, job);
  const std::vector<uint32_t> kRenderSeqno = {0x12480002, 0x3a8,  0x6010, 0, 0x7a000004,
                                              0x01104080, 0x6000, 0,      7, 0};
  check(std::search(renderJob.begin(), renderJob.end(), kRenderSeqno.begin(), kRenderSeqno.end()) !=
            renderJob.end(),
        "render's job stores its end timestamp, then writes its seqno with a PIPE_CONTROL");
  // Copy's: a flush with no write to wait for the work, the timestamp, then the seqno by
  // MI_FLUSH_DW.
  auto copyJob = lrc::emitJob(gt::kClassCopy, job);
  const std::vector<uint32_t> kCopySeqno = {0x13000002, 0, 0,          0,      0x12480002, 0x3a8,
                                            0x6010,     0, 0x13004002, 0x6004, 0,          7};
  check(std::search(copyJob.begin(), copyJob.end(), kCopySeqno.begin(), kCopySeqno.end()) !=
            copyJob.end(),
        "copy's job waits for its work, stores its end timestamp, then writes its seqno with "
        "MI_FLUSH_DW");

  // Clearing 1500 pages' flat CCS: a copy of 1024 pages and one of 476, each as xe's emit_copy_ccs
  // encodes it with the uncached MOCS index, then MI_FLUSH_DW with MI_FLUSH_DW_CCS.
  auto clear = lrc::clearCcsBatch(uint64_t{1} << 36, 1500, uint64_t{1} << 41, 3);
  const std::vector<uint32_t> kClear = {0x5227fe03, 0, 0x30000200, 0,        0x30000010,
                                        0x5223b603, 0, 0x30000200, 0x400000, 0x30000010,
                                        0x13010002, 0, 0,          0,        0x05000000};
  check(clear == kClear, "clearing 1500 pages' flat CCS");

  // rcs0's context settings on the laptop: three masked registers in one MI_LOAD_REGISTER_IMM,
  // then FF_MODE, multicast, read, modified and written through GPR 0 under DSS steering.
  auto setup = gt::setUp(primaryFacts());
  if (auto *rcs0 = setup.find(gt::kClassRender, 0)) {
    auto batch = lrc::contextWorkaroundBatch(*rcs0);
    const std::vector<uint32_t> kStart = {
        0x11000005, 0x6208, 0x200020,   0x7300,     0x10201020, 0x731c, 0x20002000,
        0x11000001, 0x20cc, 0x40000000, 0x15080001, 0x6210,     0x600,  0x11080003,
        0x608,      0x10,   0x610,      0x10,       0x0d000007};
    equal(batch.size(), size_t{41}, "rcs0's context workaround batch's length");
    check(std::equal(kStart.begin(), kStart.end(), batch.begin()),
          "rcs0's context workaround batch");
    const std::vector<uint32_t> kEnd = {0x15040001, 0x600,  0x6210, 0x11080005, 0x600,
                                        0,          0x608,  0,      0x610,      0,
                                        0x11000001, 0x20cc, 0,      0x05000000};
    check(std::equal(kEnd.begin(), kEnd.end(), batch.end() - kEnd.size()),
          "rcs0's context workaround batch's end");
  }
  auto media = gt::setUp(mediaFacts());
  if (auto *vcs0 = media.find(gt::kClassVideoDecode, 0)) {
    check(lrc::contextWorkaroundBatch(*vcs0) == std::vector<uint32_t>{0x05000000},
          "vcs0 has no context settings");
  }
}

// Page table pages from the heap, with made-up device addresses.
class FakePages : public ppgtt::Pages {
public:
  std::optional<ppgtt::Page> allocate() override {
    if (limit && (live == limit)) {
      return std::nullopt;
    }
    auto &entries = tables[next];
    entries = std::make_unique<uint64_t[]>(ppgtt::kEntries);
    std::fill_n(entries.get(), ppgtt::kEntries, uint64_t{0xbad});
    ++live;
    auto page = ppgtt::Page{.entries = entries.get(), .address = next};
    next += ppgtt::kPage;
    return page;
  }
  void free(const ppgtt::Page &page) override {
    tables.erase(page.address);
    --live;
  }
  void flush(const ppgtt::Page &page) override { flushed.push_back(page.address); }
  std::vector<uint64_t> flushed;
  std::map<uint64_t, std::unique_ptr<uint64_t[]>> tables;
  uint64_t next = 0x10000000;
  size_t live = 0;
  size_t limit = 0;
};

// `count` pages running on from `first`.
std::vector<uint64_t> run(uint64_t first, size_t count) {
  std::vector<uint64_t> pages(count);
  for (size_t page = 0; page < count; ++page) {
    pages[page] = first + page * ppgtt::kPage;
  }
  return pages;
}

// Mappings in 1 GiB, 2 MiB and hinted 4 KiB entries, as xe_pt_stage_bind chooses them, and
// unmappings that split a larger page, break a hinted run and take out the tables they empty.
void testLargePages() {
  constexpr uint64_t k2M = 2 << 20;
  constexpr uint64_t k1G = 1 << 30;
  FakePages pages;
  ppgtt::Tree tree(pages, false);
  auto huge = run(0x40000000, k2M / ppgtt::kPage);
  check(tree.map(k2M, huge, 4, false), "a 2 MiB mapping");
  equal(*tree.leaf(k2M), ppgtt::pte(0x40000000, 4, 1), "is one 2 MiB entry");
  equal(*tree.leaf(k2M + 0x1000), ppgtt::pte(0x40000000, 4, 1), "for all of it");
  equal(tree.tables(), size_t{4}, "in the root and the three tables down to 2 MiB entries");

  auto unmapped = tree.unmap(k2M + 0x1000, 0x1000);
  equal(*tree.leaf(k2M + 0x1000), uint64_t{0}, "a page unmapped from a 2 MiB entry");
  equal(*tree.leaf(k2M), ppgtt::pte(0x40000000, 4, 0),
        "splits it, keeping PAT index 4, its 64 KiB run unhinted");
  equal(*tree.leaf(k2M + 0x10000), ppgtt::pte(0x40010000, 4, 0) | ppgtt::kHint64K,
        "and the other runs hinted");
  equal(*tree.leaf(2 * k2M - 0x1000), ppgtt::pte(0x401ff000, 4, 0) | ppgtt::kHint64K, "to its end");
  check(unmapped.split && (unmapped.start == k2M) && (unmapped.end == 2 * k2M) &&
            unmapped.retired.empty(),
        "and the 2 MiB entry it split is invalidated whole");
  equal(tree.tables(), size_t{5}, "the split takes a table");
  unmapped = tree.unmap(k2M, k2M);
  equal(tree.tables(), size_t{1}, "unmapping the rest leaves the root");
  check(unmapped.retired.size() == 4, "with four tables to free");
  equal(*tree.leaf(k2M), uint64_t{0}, "and nothing mapped");

  auto unaligned = run(0x40001000, k2M / ppgtt::kPage);
  check(tree.map(k2M, unaligned, 2, false), "a mapping from memory not 2 MiB-aligned");
  equal(*tree.leaf(k2M), ppgtt::pte(0x40001000, 2, 0), "takes 4 KiB entries, unhinted");
  tree.unmap(k2M, k2M);

  // 20 pages from a 64 KiB-aligned address: the first run whole and hinted, the next only in part.
  auto twenty = run(0x90000, 20);
  check(tree.map(0x400000, twenty, 2, false), "a mapping of 20 pages");
  equal(*tree.leaf(0x40f000), ppgtt::pte(0x9f000, 2, 0) | ppgtt::kHint64K, "a run it holds whole");
  equal(*tree.leaf(0x410000), ppgtt::pte(0xa0000, 2, 0), "and one it holds in part");
  auto one = run(0x200000, 1);
  check(tree.map(0x404000, one, 2, false), "a page mapped over the run");
  equal(*tree.leaf(0x400000), ppgtt::pte(0x90000, 2, 0), "takes its hint off");
  equal(*tree.leaf(0x404000), ppgtt::pte(0x200000, 2, 0), "and replaces its page");

  // A 2 MiB range a table already holds takes 4 KiB entries.
  check(tree.map(0x600000 + 0x1000, one, 2, false), "a page in a 2 MiB range");
  check(tree.map(0x600000, huge, 2, false), "and the range mapped over it");
  equal(*tree.leaf(0x600000), ppgtt::pte(0x40000000, 2, 0) | ppgtt::kHint64K,
        "takes hinted 4 KiB entries");

  check(tree.mapNull(4 * k2M, k2M + 0x1000), "a NULL mapping of 2 MiB and a page");
  equal(*tree.leaf(4 * k2M), ppgtt::empty(1, true), "is a NULL 2 MiB entry");
  equal(*tree.leaf(5 * k2M), ppgtt::empty(0, true), "and a NULL page");
  unmapped = tree.unmap(4 * k2M + 0x1000, 0x1000);
  equal(*tree.leaf(4 * k2M), ppgtt::empty(0, true), "a NULL 2 MiB entry splits as NULL pages");
  equal(*tree.leaf(4 * k2M + 0x1000), uint64_t{0}, "less the one unmapped");

  auto gigabyte = run(0x80000000, k1G / ppgtt::kPage);
  check(tree.map(k1G, gigabyte, 2, true), "a 1 GiB mapping");
  equal(*tree.leaf(k1G + 0x12345000), ppgtt::pte(0x80000000, 2, 2, true), "is one 1 GiB entry");
  unmapped = tree.unmap(k1G + k2M, 0x1000);
  equal(*tree.leaf(k1G), ppgtt::pte(0x80000000, 2, 1, true), "splits into 2 MiB entries");
  equal(*tree.leaf(k1G + k2M + 0x1000), ppgtt::pte(0x80201000, 2, 0, true),
        "and the one unmapped from into pages, unhinted in the run unmapped from");
  equal(*tree.leaf(k1G + k2M + 0x10000), ppgtt::pte(0x80210000, 2, 0, true) | ppgtt::kHint64K,
        "and hinted in the others");
  check((unmapped.start == k1G) && (unmapped.end == 2 * k1G), "invalidating the 1 GiB whole");
}

// The page tables' entries as xe encodes them (xelp_pte_encode_addr, xelp_pde_encode_bo,
// __xe_pt_empty_pte), the PAT indices a mapping may use, and selective invalidations' ranges.
void testPageTables() {
  equal(ppgtt::pde(0x12345000), uint64_t{0x1234501b}, "a table entry, uncached");
  equal(ppgtt::pte(0x5000, 1, 0), uint64_t{0x500b}, "a cached coherent 4 KiB entry");
  equal(ppgtt::pte(0x5000, 31, 0, true),
        uint64_t{0x5000 | 0x1 | 0x8 | 0x10 | 0x80} | (uint64_t{1} << 62) | (uint64_t{1} << 61),
        "PAT index 31, read-only");
  equal(ppgtt::pte(0x200000, 4, 1), uint64_t{0x200000 | 0x3 | 0x1000 | 0x80},
        "a 2 MiB entry with PAT bit 2");
  equal(ppgtt::empty(0, true), uint64_t{0x213}, "an empty 4 KiB entry with scratch pages");
  equal(ppgtt::empty(2, true), uint64_t{0x293}, "an empty 1 GiB entry with scratch pages");
  equal(ppgtt::empty(0, false), uint64_t{0}, "an empty entry without scratch pages");

  check(!ppgtt::patProblem(1) && !ppgtt::patProblem(2) && !ppgtt::patProblem(22),
        "coherent PAT indices map");
  check(ppgtt::patProblem(0) && ppgtt::patProblem(3) && ppgtt::patProblem(6),
        "non-coherent PAT indices are refused");
  check(ppgtt::patProblem(9) && ppgtt::patProblem(12),
        "compressed PAT indices that are not coherent are refused");
  check(!ppgtt::patProblem(gt::kPatCompressedCoherent) &&
            ppgtt::compressed(gt::kPatCompressedCoherent) &&
            (ppgtt::coherence(gt::kPatCompressedCoherent) == ppgtt::Coherence::kOneWay),
        "the compressed coherent PAT index maps");
  check(ppgtt::compressed(gt::kPatCompressedUncached) &&
            (ppgtt::coherence(gt::kPatCompressedUncached) == ppgtt::Coherence::kNone),
        "the PAT index flat CCS is cleared through is compressed");
  check(ppgtt::patProblem(17) && ppgtt::patProblem(32), "reserved PAT indices are refused");
  check(ppgtt::coherence(7) == ppgtt::Coherence::kTwoWay, "PAT index 7 is coherent both ways");

  auto range = ppgtt::invalidationRange(0x1000, 0x2000);
  check((range.start == 0x1000) && (range.length == 0x1000), "one page's invalidation");
  range = ppgtt::invalidationRange(0x1000, 0x3000);
  check((range.start == 0) && (range.length == 0x4000), "two straddling pages' invalidation");
  range = ppgtt::invalidationRange(0x200000, 0x400000);
  check((range.start == 0) && (range.length == (16u << 20)), "2 MiB rounds to 16 MiB");

  {
    FakePages pages;
    ppgtt::Tree tree(pages, true);
    check(tree.valid(), "a tree with scratch pages");
    equal(tree.descriptor(), uint64_t{0x1000001b}, "the root's entry");
    // The scratch tables, the 1 GiB one first, then the root that points at them, written back,
    // and each level's empty entries as xe's: the root's and the level-3 scratch table's pointing
    // a level down, the level-2 one's NULL 1 GiB leaves.
    check(pages.flushed == std::vector<uint64_t>{0x10001000, 0x10002000, 0x10000000},
          "a new tree's tables are written back, the scratch tables first");
    equal(pages.tables[0x10000000][0], ppgtt::pde(0x10002000), "the root's empty entry");
    equal(pages.tables[0x10002000][511], ppgtt::pde(0x10001000),
          "the level-3 scratch table's entry");
    equal(pages.tables[0x10001000][0], ppgtt::empty(2, true), "the level-2 scratch table's entry");
    pages.flushed.clear();
    equal(tree.tables(), size_t{3}, "the root and two scratch tables");
    constexpr uint64_t kHigh = 0x0000'0008'0000'0000;
    equal(*tree.leaf(kHigh), ppgtt::empty(2, true), "unmapped space reads scratch");
    uint64_t addresses[] = {0xa000, 0xb000};
    check(tree.map(kHigh, addresses, 1, false), "a mapping");
    equal(tree.tables(), size_t{7}, "a mapping's four tables");
    // Each new table before its parent's entry, then the root and the level-3, -2 and -1 tables
    // that gained entries, and the leaf table with the mapping, once each.
    equal(pages.flushed.size(), size_t{9}, "a mapping's write-backs");
    if (pages.flushed.size() == 9) {
      check((pages.flushed[0] == 0x10003000) && (pages.flushed[1] == 0x10004000) &&
                (pages.flushed[2] == 0x10005000) && (pages.flushed[3] == 0x10006000),
            "new tables are written back before their parents");
      std::vector<uint64_t> after(pages.flushed.begin() + 4, pages.flushed.end());
      std::sort(after.begin(), after.end());
      check(after ==
                std::vector<uint64_t>{0x10000000, 0x10003000, 0x10004000, 0x10005000, 0x10006000},
            "the changed tables are written back once each");
    }
    // A new level-3 table's empty entries point at the shared 1 GiB scratch table.
    equal(pages.tables[0x10003000][1], ppgtt::pde(0x10001000), "a new level-3 table's entry");
    pages.flushed.clear();
    equal(*tree.leaf(kHigh), uint64_t{0xa00b}, "the first page's entry");
    equal(*tree.leaf(kHigh + 0x1000), uint64_t{0xb00b}, "the second page's entry");
    equal(*tree.leaf(kHigh + 0x2000), ppgtt::empty(0, true), "its neighbor reads scratch");
    equal(*tree.leaf(kHigh + 0x200000), ppgtt::empty(1, true), "the next 2 MiB reads scratch");
    check(tree.mapNull(kHigh + 0x2000, 0x1000), "a NULL mapping");
    equal(*tree.leaf(kHigh + 0x2000), ppgtt::empty(0, true), "a NULL entry");
    pages.flushed.clear();
    // The NULL page reads as scratch does, so unmapping the two pages leaves the four tables empty.
    auto unmapped = tree.unmap(kHigh, 0x2000);
    equal(*tree.leaf(kHigh), ppgtt::empty(2, true), "an unmapped page reads scratch");
    check(pages.flushed == std::vector<uint64_t>{0x10000000},
          "unmapping writes back only the root, whose entry changed");
    equal(tree.tables(), size_t{3}, "unmapping takes out the tables it emptied");
    check(unmapped.retired.size() == 4, "and gives them back to free");
    check(unmapped.split && (unmapped.start == kHigh) && (unmapped.end == kHigh + 0x10000),
          "an unmapping invalidates the 64 KiB run it ends within");
    check(!tree.map(kHigh + 0x800, addresses, 1, false), "an unaligned mapping is refused");
    check(!tree.map(ppgtt::kAddressLimit - 0x1000, addresses, 1, false),
          "a mapping past 48 bits is refused");
  }
  {
    FakePages pages;
    {
      ppgtt::Tree tree(pages, false);
      equal(*tree.leaf(0x1000), uint64_t{0}, "unmapped space without scratch pages");
      uint64_t address[] = {0xc000};
      check(tree.map(0x1000, address, 2, false), "a mapping without scratch pages");
      equal(*tree.leaf(0x2000), uint64_t{0}, "its neighbor without scratch pages");
    }
    equal(pages.live, size_t{0}, "a tree frees its tables");
  }
  {
    FakePages pages;
    pages.limit = 2;
    ppgtt::Tree tree(pages, true);
    check(!tree.valid(), "a tree without room for its scratch tables");
    equal(pages.live, size_t{0}, "a failed tree frees what it had");
  }
  testLargePages();

  std::vector<uint32_t> store;
  lrc::storeThroughVm(store, 0x0000'7fff'f000'1000, 0x600d0000);
  check(store == std::vector<uint32_t>{0x10000002, 0xf0001000, 0x7fff, 0x600d0000},
        "a store through the page tables");
  equal(lrc::descriptor(0x01dbd000, true), uint64_t{0x01dbd119}, "a context descriptor in a VM");
}

// The answers xe gave on the laptop (intel-gpu-capture-20261130-085052/xe-query.txt), as dwords.
constexpr uint32_t kGtList[] = {
    0x00000002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x0124f800, 0x00000001, 0x00000000,
    0x00000000, 0x00000000, 0x0003001e, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00000000, 0x0124f800, 0x00000001, 0x00000000,
    0x00000000, 0x00000000, 0x0002001e, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000};
constexpr uint32_t kEngines[] = {
    0x00000005, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000004, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000001,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000003,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000};
constexpr uint32_t kTopology[] = {
    0x00010000, 0x00000010, 0x00000003, 0x00000000, 0x00000000, 0x00000000, 0x00020000, 0x00000010,
    0x00000003, 0x00000000, 0x00000000, 0x00000000, 0x00030000, 0x00000008, 0x00000003, 0x00000000,
    0x00050000, 0x00000008, 0x000000ff, 0x00000000, 0x00010001, 0x00000010, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00020001, 0x00000010, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00050001, 0x00000008, 0x00000000, 0x00000000};

void checkAnswer(const xe::Description &description, uint32_t query,
                 std::span<const uint32_t> expected, const char *what) {
  int32_t error = 0;
  auto answer = xe::answer(description, query, {}, error);
  if (!answer || (answer->size() != expected.size_bytes()) ||
      std::memcmp(answer->data(), expected.data(), expected.size_bytes())) {
    std::fprintf(stderr, "FAIL: %s: %zu bytes (error %d), expected %zu\n", what,
                 answer ? answer->size() : 0, error, expected.size_bytes());
    ++failures;
  }
}

// The xe native context's device queries for the laptop's GTs against what xe answered there:
// the GTs, engines (BCS8 kept back) and topology byte for byte, CONFIG as far as it does not
// differ by design (no flags but the compression hint, and that only with compression; normal
// priority at most), and the firmware and refused queries.
void testQueries() {
  xe::Description description;
  description.deviceId = 0xfd80;
  description.revision = 1;
  description.referenceClock = gt::timestampHz(0x80000014);
  description.facts = {primaryFacts(), mediaFacts()};
  description.euMask = 0xff;
  auto primary = gt::setUp(primaryFacts());
  auto media = gt::setUp(mediaFacts());
  for (uint16_t index = 0; index < 2; ++index) {
    for (const auto &engine : (index ? media : primary).engines) {
      auto engineClass = xe::clientClass(engine.engineClass);
      if (engineClass && !((engine.engineClass == gt::kClassCopy) && (engine.instance == 8))) {
        description.engines.push_back(
            {*engineClass, static_cast<uint16_t>(engine.logicalInstance), index});
      }
    }
  }
  description.memoryTotal = uint64_t{4} << 30;
  description.memoryUsed = uint64_t{1} << 20;
  std::vector<uint32_t> table = {1, 1, 1, 70, 1, 2};
  description.hwconfig = table;
  description.submissionVersion = (1 << 16) | (46 << 8);
  description.maxPriority = 1;

  equal(description.referenceClock, uint32_t{19200000}, "the reference clock");
  checkAnswer(description, DRM_XE_DEVICE_QUERY_GT_LIST, kGtList, "GT_LIST");
  checkAnswer(description, DRM_XE_DEVICE_QUERY_ENGINES, kEngines, "ENGINES");
  checkAnswer(description, DRM_XE_DEVICE_QUERY_GT_TOPOLOGY, kTopology, "GT_TOPOLOGY");
  constexpr uint32_t kConfig[] = {5, 0, 0x1fd80, 0, 0, 0, 0x1000, 0, 48, 0, 1, 0};
  checkAnswer(description, DRM_XE_DEVICE_QUERY_CONFIG, kConfig, "CONFIG");
  description.compression = true;
  constexpr uint32_t kCompressionConfig[] = {5, 0, 0x1fd80, 0, 0x8, 0, 0x1000, 0, 48, 0, 1, 0};
  checkAnswer(description, DRM_XE_DEVICE_QUERY_CONFIG, kCompressionConfig,
              "CONFIG with compression");
  description.compression = false;
  checkAnswer(description, DRM_XE_DEVICE_QUERY_HWCONFIG, table, "HWCONFIG");

  int32_t error = 0;
  auto regions = xe::answer(description, DRM_XE_DEVICE_QUERY_MEM_REGIONS, {}, error);
  check(regions && (regions->size() == 8 + sizeof(drm_xe_mem_region)), "MEM_REGIONS' size");
  if (regions && (regions->size() == 8 + sizeof(drm_xe_mem_region))) {
    drm_xe_mem_region region{};
    std::memcpy(&region, regions->data() + 8, sizeof(region));
    check((region.mem_class == DRM_XE_MEM_REGION_CLASS_SYSMEM) && (region.min_page_size == 4096) &&
              (region.total_size == description.memoryTotal) &&
              (region.used == description.memoryUsed) && !region.cpu_visible_size,
          "MEM_REGIONS' system memory");
  }

  drm_xe_query_uc_fw_version version{};
  version.uc_type = XE_QUERY_UC_TYPE_GUC_SUBMISSION;
  std::span<const uint8_t> in(reinterpret_cast<const uint8_t *>(&version), sizeof(version));
  auto guc = xe::answer(description, DRM_XE_DEVICE_QUERY_UC_FW_VERSION, in, error);
  check(guc && (guc->size() == sizeof(version)), "UC_FW_VERSION answers for the GuC");
  if (guc && (guc->size() == sizeof(version))) {
    std::memcpy(&version, guc->data(), sizeof(version));
    check((version.major_ver == 1) && (version.minor_ver == 46) && !version.patch_ver,
          "the GuC's submission version");
  }
  version.uc_type = XE_QUERY_UC_TYPE_HUC;
  check(!xe::answer(description, DRM_XE_DEVICE_QUERY_UC_FW_VERSION, in, error) &&
            (error == -ENODEV),
        "UC_FW_VERSION for a HuC that does not run");
  auto running = description;
  running.hucVersion = (10u << 16) | (3u << 8) | 3u;
  auto huc = xe::answer(running, DRM_XE_DEVICE_QUERY_UC_FW_VERSION, in, error);
  check(huc && (huc->size() == sizeof(version)), "UC_FW_VERSION answers for a running HuC");
  if (huc && (huc->size() == sizeof(version))) {
    drm_xe_query_uc_fw_version answered{};
    std::memcpy(&answered, huc->data(), sizeof(answered));
    check((answered.major_ver == 10) && (answered.minor_ver == 3) && (answered.patch_ver == 3),
          "the HuC's release");
  }
  version.uc_type = 7;
  check(!xe::answer(description, DRM_XE_DEVICE_QUERY_UC_FW_VERSION, in, error) &&
            (error == -EINVAL),
        "UC_FW_VERSION for a microcontroller xe does not have");
  check(!xe::answer(description, DRM_XE_DEVICE_QUERY_UC_FW_VERSION, {}, error) &&
            (error == -EINVAL),
        "UC_FW_VERSION without its input");
  check(!xe::answer(description, DRM_XE_DEVICE_QUERY_OA_UNITS, {}, error) && (error == -EOPNOTSUPP),
        "OA_UNITS is not offered");
  check(!xe::answer(description, 99, {}, error) && (error == -EINVAL), "an unknown query");
}

void testHwconfig() {
  // Two of the table's entries from the laptop's, and one of two dwords.
  std::vector<uint32_t> table = {1, 1, 1, 70, 1, 2, 99, 2, 5, 6};
  auto entries = parseHwconfig(table);
  check(entries && (entries->size() == 3), "a table parses");
  if (entries && (entries->size() == 3)) {
    equal((*entries)[1].key, uint32_t{70}, "the second key");
    equal((*entries)[1].values[0], uint32_t{2}, "the second value");
    equal((*entries)[2].values.size(), size_t{2}, "the third's length");
  }
  table.back() = 7;
  table.push_back(0);
  check(!parseHwconfig(table), "a dangling dword is refused");
  table.pop_back();
  table[7] = 3;
  check(!parseHwconfig(table), "an entry past the end is refused");
}
} // namespace

int main() {
  testPat();
  testParameters();
  testMessages();
  testCapture();
  testStatus();
  testFirmware();
  testHucFirmware();
  testAds();
  testHwconfig();
  testSettings();
  testRules();
  testEngines();
  testContexts();
  testPageTables();
  testQueries();
  if (failures) {
    std::fprintf(stderr, "%d failures\n", failures);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
