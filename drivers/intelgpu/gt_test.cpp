/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel GT host test
 *   Desktop Drivers
 **********************************************************/
#include "gt_registers.h"
#include "gt_setup.h"
#include "guc_abi.h"
#include "guc_firmware.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <span>
#include <vector>

// The GT's arithmetic, checked against what Linux 7.2.15's xe wrote on the XPS 13 when it bound the
// GPU on 2026-11-29 (intel-gpu-capture-20261129-200419's probe trace): the PAT, the GuC's
// parameters for the addresses xe chose, and its messages; the save-restore lists, given what xe
// read before each write; the engines' interrupts, idle delays and MOCS; and the vendored GuC
// firmware's header.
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

// xe's SOFT_SCRATCH writes: the log at 0xa5a000 and the ADS at 0xb6f000 on GT0, the log at
// 0x1e13000 and the ADS at 0x1f28000 on GT1, device fd80 revision 1. The minimal loads' are from
// the probe trace; the full loads' from xe_guc_init_post_hwconfig's log in the same capture.
void testParameters() {
  GucParameters primary{.logAddress = 0xa5a000,
                        .adsAddress = 0xb6f000,
                        .deviceId = 0xfd80,
                        .revision = 1,
                        .compute = true};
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
                      .full = true};
  auto values = media.values();
  equal(values[guc::kParameterLog], uint32_t{0x01e133f7}, "GT1's log parameter");
  equal(values[guc::kParameterWorkarounds], uint32_t{0}, "GT1's workarounds");
  equal(values[guc::kParameterFeatures], uint32_t{0x14}, "GT1's features");
  equal(values[guc::kParameterAds], uint32_t{0x3e50}, "GT1's ADS parameter");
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

void testSettings() {
  constexpr Written kPrimaryGt[] = {{0x4148, 0xf, 0x0},
                                    {0x8828, 0x800000, 0x800000},
                                    {0xb104, 0x8004440, 0x8104440},
                                    {0xb108, 0x20200000, 0x30200000},
                                    {0xb158, 0x1ff, 0x7f},
                                    {0xc50c, 0x10000, 0x10002}};
  checkSettings(gt::gtSettings(false), kPrimaryGt, "GT0's save-restore list");
  constexpr Written kMediaGt[] = {{0x4148, 0xf, 0x0},
                                  {0x82a8, 0x800000, 0x800000},
                                  {0xb604, 0x8004440, 0x8104440},
                                  {0xb608, 0x20200000, 0x30200000},
                                  {0xb658, 0x1ff, 0x7f},
                                  {0xc50c, 0x10000, 0x10002},
                                  {0x1c3f10, 0x0, 0x400000},
                                  {0x1c3f1c, 0x0, 0x8}};
  checkSettings(gt::gtSettings(true), kMediaGt, "GT1's save-restore list");

  constexpr Written kRcs0[] = {
      {0x2098, 0, 0xffffffff}, {0x20c4, 0, 0x3f7e0306}, {0x20d4, 0, 0x800080},
      {0x229c, 0, 0x80008},    {0x24d0, 0, 0x6210},     {0x24d4, 0, 0x62a8},
      {0x24d8, 0, 0x5000dafc}, {0x24dc, 0, 0x5000db01}, {0x24e0, 0, 0x4000db1c},
      {0xe194, 0, 0x400040},   {0xe4c4, 0, 0x400040},   {0xe530, 0, 0x400},
      {0xe5f4, 0, 0x10001000}, {0x14800, 0, 0x10001}};
  constexpr Written kBcs8[] = {{0x3ee098, 0, 0xffffffff},
                               {0x3ee0c4, 0, 0x3f7e0306},
                               {0x3ee0d4, 0, 0x800080},
                               {0x3ee29c, 0, 0x80008}};
  constexpr Written kCcs0[] = {{0x1a098, 0, 0xffffffff}, {0x1a0c4, 0, 0x3f7e0306},
                               {0x1a0d4, 0, 0x800080},   {0x1a29c, 0, 0x80008},
                               {0x1a4d0, 0, 0x5000dafc}, {0x1a4d4, 0, 0x5000db01},
                               {0x1a4d8, 0, 0x4000db1c}};
  constexpr Written kVcs0[] = {
      {0x1c0098, 0, 0xffffffff}, {0x1c00c4, 0, 0x3f7e0306}, {0x1c029c, 0, 0x80008},
      {0x1c04d0, 0, 0x5039319c}, {0x1c04d4, 0, 0x503931a1}, {0x1c04d8, 0, 0x403931d0},
      {0x1c04dc, 0, 0x5039419c}, {0x1c04e0, 0, 0x503941a1}, {0x1c04e4, 0, 0x403941d0},
      {0x1c04e8, 0, 0x5039499c}, {0x1c04ec, 0, 0x503949a1}, {0x1c04f0, 0, 0x403949d0}};
  constexpr Written kGsccs0[] = {
      {0x11a098, 0, 0xffffffff}, {0x11a0c4, 0, 0x3f7e0306}, {0x11a29c, 0, 0x80008}};
  auto primary = gt::engines(false);
  auto media = gt::engines(true);
  equal(primary.size(), size_t{4}, "GT0's engines");
  equal(media.size(), size_t{3}, "GT1's engines");
  if ((primary.size() == 4) && (media.size() == 3)) {
    checkSettings(primary[0].settings, kRcs0, "rcs0's list");
    checkSettings(primary[2].settings, kBcs8, "bcs8's list");
    checkSettings(primary[3].settings, kCcs0, "ccs0's list");
    checkSettings(media[0].settings, kVcs0, "vcs0's list");
    checkSettings(media[2].settings, kGsccs0, "gsccs0's list");
    // Each list in ascending order, as the GuC's register lists are kept.
    for (auto list : {primary, media}) {
      for (const auto &engine : list) {
        for (size_t index = 1; index < engine.settings.size(); ++index) {
          check(engine.settings[index - 1].reg < engine.settings[index].reg,
                "an engine's list ascends");
        }
      }
    }
    // The status pages xe gave rcs0 and vcs0, at their engines' RING_HWS_PGA.
    equal(gt::ringHwsPga(primary[0].base), uint32_t{0x2080}, "rcs0's RING_HWS_PGA");
    equal(gt::ringHwsPga(media[0].base), uint32_t{0x1c0080}, "vcs0's RING_HWS_PGA");
  }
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
  equal(gt::kMediaPowergates, uint32_t{0x1a}, "GT1's power gating");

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
  testStatus();
  testFirmware();
  testAds();
  testHwconfig();
  testSettings();
  testEngines();
  if (failures) {
    std::fprintf(stderr, "%d failures\n", failures);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
