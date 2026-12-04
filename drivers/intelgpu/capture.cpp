/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The registers the GuC captures at a hang
 *   Desktop Drivers
 **********************************************************/
#include "capture.h"

#include "gt_setup.h"

#include <cstdio>
#include <cstring>
#include <optional>

namespace desktop::intel_gpu::capture {
namespace {
using Part = Register::Part;

// COMMON_XELP_BASE_GLOBAL.
constexpr Register kGlobal[] = {{0xa188, "FORCEWAKE_GT"}};

// COMMON_BASE_ENGINE_INSTANCE, from the engine's base.
constexpr Register kInstance[] = {
    {0x98, "HWSTAM"},
    {0x80, "RING_HWS_PGA"},
    {0x34, "RING_HEAD"},
    {0x30, "RING_TAIL"},
    {0x3c, "RING_CTL"},
    {0x9c, "RING_MI_MODE"},
    {0x29c, "GFX_MODE"},
    {0xb8, "RING_ESR"},
    {0xb4, "RING_EMR"},
    {0xb0, "RING_EIR"},
    {0xa8, "RING_IMR"},
    {0x68, "IPEHR"},
    {0x6c, "RING_INSTDONE"},
    {0x108, "INDIRECT_RING_STATE"},
    {0x240, "CURRENT_LRCA"},
    {0x74, nullptr, Part::kLow},
    {0x5c, "ACTHD", Part::kHigh},
    {0x140, nullptr, Part::kLow},
    {0x168, "RING_BBADDR", Part::kHigh},
    {0x38, nullptr, Part::kLow},
    {0x48, "RING_START", Part::kHigh},
    {0x78, nullptr, Part::kLow},
    {0x60, "RING_DMA_FADD", Part::kHigh},
    {0x234, nullptr, Part::kLow},
    {0x238, "RING_EXECLIST_STATUS", Part::kHigh},
    {0x510, nullptr, Part::kLow},
    {0x514, "RING_EXECLIST_SQ_CONTENTS", Part::kHigh},
};

// COMMON_XELP_RC_CLASS, which graphics 12.55 and later keep of the render and compute class list.
constexpr Register kRenderComputeClass[] = {{0x14800, "RCU_MODE"}};

// XELP_VEC_CLASS_REGS.
constexpr Register kVideoEnhanceClass[] = {{0x1cc000, "SFC_DONE[0]"},
                                           {0x1cd000, "SFC_DONE[1]"},
                                           {0x1ce000, "SFC_DONE[2]"},
                                           {0x1cf000, "SFC_DONE[3]"}};

// GUC_CAPTURELISTHDR_NUMDESCR, and the header fields of what the GuC writes.
constexpr uint32_t kListCountMask = 0xffff;
constexpr uint32_t kGroupCaptures = 0xff;
constexpr unsigned kGroupTypeShift = 8;
constexpr uint32_t kHeaderType = 0xf;
constexpr unsigned kHeaderClassShift = 4;
constexpr unsigned kHeaderInstanceShift = 8;
constexpr uint32_t kHeaderEntries = 0x3ff;
// What the GuC overwrites in each guc_mmio_reg.
constexpr uint32_t kUnwritten = 0xdeadf00d;

// The byte stream between two offsets of a ring, read a dword at a time.
class Reader {
public:
  Reader(std::span<const uint8_t> ring, uint32_t read, uint32_t write)
      : ring_(ring), at_(read), end_(write) {}

  // Bytes left before the end.
  size_t left() const { return end_ >= at_ ? end_ - at_ : (ring_.size() - at_) + end_; }

  // The next `count` dwords, or false with nothing taken where fewer are left.
  bool take(uint32_t *out, size_t count) {
    if (left() < count * 4) {
      return false;
    }
    for (size_t index = 0; index < count; ++index) {
      if (at_ + 4 > ring_.size()) {
        at_ = 0;
      }
      std::memcpy(&out[index], ring_.data() + at_, 4);
      at_ += 4;
      if (at_ == ring_.size()) {
        at_ = 0;
      }
    }
    return true;
  }

private:
  std::span<const uint8_t> ring_;
  uint32_t at_;
  uint32_t end_;
};
} // namespace

unsigned captureClass(unsigned engineClass) {
  switch (engineClass) {
  case gt::kClassRender:
  case gt::kClassCompute:
    return kClassRenderCompute;
  case gt::kClassVideoDecode:
    return kClassVideo;
  case gt::kClassVideoEnhance:
    return kClassVideoEnhance;
  case gt::kClassCopy:
    return kClassBlitter;
  default:
    return kClassGscOther;
  }
}

std::span<const Register> list(unsigned type, unsigned captureClass) {
  switch (type) {
  case kTypeGlobal:
    return kGlobal;
  case kTypeClass:
    if (captureClass == kClassRenderCompute) {
      return kRenderComputeClass;
    }
    if (captureClass == kClassVideoEnhance) {
      return kVideoEnhanceClass;
    }
    return {};
  case kTypeInstance:
    return captureClass < kClasses ? std::span<const Register>(kInstance)
                                   : std::span<const Register>();
  default:
    return {};
  }
}

std::vector<uint32_t> encode(std::span<const Register> registers) {
  std::vector<uint32_t> out = {static_cast<uint32_t>(registers.size()) & kListCountMask};
  for (const auto &reg : registers) {
    out.insert(out.end(), {reg.offset, kUnwritten, 0, 0});
  }
  return out;
}

std::vector<Group> parse(std::span<const uint8_t> ring, uint32_t read, uint32_t write) {
  std::vector<Group> groups;
  if ((read >= ring.size()) || (write > ring.size()) || (read % 4) || (write % 4)) {
    return groups;
  }
  Reader reader(ring, read, write % ring.size());
  while (reader.left()) {
    uint32_t groupHeader[2];
    if (!reader.take(groupHeader, 2)) {
      break;
    }
    Group group;
    group.partial = ((groupHeader[1] >> kGroupTypeShift) & 0xff) != 0;
    auto captures = groupHeader[1] & kGroupCaptures;
    bool complete = true;
    for (uint32_t index = 0; index < captures; ++index) {
      uint32_t header[5];
      if (!reader.take(header, 5)) {
        complete = false;
        break;
      }
      Captured captured;
      captured.type = header[1] & kHeaderType;
      captured.captureClass = (header[1] >> kHeaderClassShift) & 0xf;
      captured.instance = (header[1] >> kHeaderInstanceShift) & 0xf;
      captured.lrca = header[2];
      captured.gucId = header[3];
      auto entries = header[4] & kHeaderEntries;
      for (uint32_t entry = 0; entry < entries; ++entry) {
        uint32_t reg[4];
        if (!reader.take(reg, 4)) {
          complete = false;
          break;
        }
        captured.values.emplace_back(reg[0], reg[1]);
      }
      if (!complete) {
        break;
      }
      // Types past the instance one are skipped, as xe skips them.
      if (captured.type < kTypes) {
        group.captures.push_back(std::move(captured));
      }
    }
    if (!complete) {
      break;
    }
    groups.push_back(std::move(group));
  }
  return groups;
}

std::string describe(const Captured &captured) {
  auto registers = list(captured.type, captured.captureClass);
  std::string text;
  auto add = [&text](const char *name, uint32_t offset, uint64_t value, bool wide) {
    char part[96];
    if (name) {
      snprintf(part, sizeof(part), "%s%s 0x%0*llx", text.empty() ? "" : ", ", name, wide ? 16 : 8,
               static_cast<unsigned long long>(value));
    } else {
      snprintf(part, sizeof(part), "%s%#x 0x%08llx", text.empty() ? "" : ", ", offset,
               static_cast<unsigned long long>(value));
    }
    text += part;
  };
  std::optional<uint32_t> low;
  for (const auto &[offset, value] : captured.values) {
    // An instance list's offsets are from the engine's base, which is a multiple of 4 KiB, in case
    // the GuC gives them with it added.
    auto relative = captured.type == kTypeInstance ? offset & 0xfff : offset;
    const Register *named = nullptr;
    for (const auto &reg : registers) {
      if ((reg.offset == offset) || (reg.offset == relative)) {
        named = &reg;
        break;
      }
    }
    if (named && (named->part == Part::kLow)) {
      low = value;
      continue;
    }
    if (named && (named->part == Part::kHigh)) {
      add(named->name, offset, (uint64_t{value} << 32) | low.value_or(0), true);
      low.reset();
      continue;
    }
    add(named ? named->name : nullptr, offset, value, false);
  }
  return text;
}
} // namespace desktop::intel_gpu::capture
