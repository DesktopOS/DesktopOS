/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel GT host test
 *   Desktop Drivers
 **********************************************************/
#include "gt_registers.h"
#include "guc_abi.h"
#include "guc_firmware.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>

// The GT's arithmetic, checked against what Linux 7.2.15's xe wrote on the XPS 13 when it bound the
// GPU on 2026-11-29 (intel-gpu-capture-20261129-200419's probe trace): the PAT, the GuC's
// parameters for the addresses xe chose, and its messages; and the vendored GuC firmware's header.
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
  if (failures) {
    std::fprintf(stderr, "%d failures\n", failures);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
