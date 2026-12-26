/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display buffer allocation and watermarks
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>

// The share of the display buffer (DBUF) each lit pipe's planes get, the watermarks that say how
// early each level of memory power saving must wake to refill it, and the memory bus (MBUS) between
// them, as Linux's skl_watermark.c computes them on display 30 for pipes with one unscaled,
// unrotated 32-bit plane each, linear or Tile4, and a 256-pixel ARGB cursor in its fixed share.
// Arithmetic only, so it is tested on the build machine against the values xe wrote on the XPS 13
// (display_test.cpp). See drivers/intelgpu/README.md.
namespace desktop::intel_gpu::watermarks {

inline constexpr unsigned kLevels = 6;

// What the display reports of memory: MTL_LATENCY_LP0_LP1, _LP2_LP3, _LP4_LP5 and _SAGV, and
// MTL_MEM_SS_INFO_GLOBAL, whose QGV point count says whether SAGV's block time applies.
struct Memory {
  uint32_t latency01 = 0;
  uint32_t latency23 = 0;
  uint32_t latency45 = 0;
  uint32_t sagv = 0;
  uint32_t info = 0;
};

// The picture a pipe shows: its pixel clock, line length and width, and whether the plane's surface
// is in Tile4, which the display fetches four rows at a time, rather than linear.
struct Picture {
  uint32_t pixelClockKhz = 0;
  uint32_t horizontalTotal = 0;
  uint32_t width = 0;
  bool tiled = false;
};

inline constexpr uint32_t kBufferBlocks = 4096;

// A pipe's share of the display buffer, in blocks of 512 bytes: where it starts, counted from the
// start of the half it is in, as the registers count it, and its size; and whether the pipe is the
// only one lit, whose cursor gets more.
struct Share {
  uint32_t start = 0;
  uint32_t size = kBufferBlocks;
  bool alone = true;
  bool operator==(const Share &) const = default;
};

// One pipe's registers' values.
struct Values {
  std::array<uint32_t, kLevels> plane{}; // PLANE_WM(A, 1, 0..5)
  uint32_t transition = 0;               // PLANE_WM_TRANS
  uint32_t sagv = 0;                     // PLANE_WM_SAGV
  uint32_t sagvTransition = 0;           // PLANE_WM_SAGV_TRANS
  uint32_t buffer = 0;                   // PLANE_BUF_CFG
  uint32_t minimumBuffer = 0;            // PLANE_MIN_BUF_CFG
  uint32_t cursorBuffer = 0;             // CUR_BUF_CFG
  // The cursor's, for while it is on; all zero while it is off, as xe writes them.
  std::array<uint32_t, kLevels> cursor{}; // CUR_WM(A, 0..5)
  uint32_t cursorTransition = 0;          // CUR_WM_TRANS
  uint32_t cursorSagv = 0;                // CUR_WM_SAGV
  uint32_t cursorSagvTransition = 0;      // CUR_WM_SAGV_TRANS
  uint32_t linetime = 0;                  // WM_LINETIME
  bool operator==(const Values &) const = default;
};

// The registers all pipes share, for the memory clock's ratio to the CD clock and how the pipes
// share the MBUS.
struct Bus {
  uint32_t dbuf = 0;     // DBUF_CTL_S0..3
  uint32_t mbus = 0;     // MBUS_CTL's fields this sets: join, hashing, pipe, throttle
  uint32_t mbusMask = 0; // which they are
  uint32_t dbox = 0;     // each lit pipe's PIPE_MBUS_DBOX_CTL
};

// MBUS_CTL's pipe the bus is joined for, or was until it is no longer; none with all bits set.
inline constexpr uint32_t kPipeSelectMask = 7u << 26;
constexpr uint32_t pipeSelect(unsigned pipe) { return pipe << 26; }

namespace detail {
inline constexpr uint32_t kBlockBytes = 512;
inline constexpr uint32_t kCursorWidth = 256;
inline constexpr uint32_t kUnusable = 0xffff;

constexpr uint64_t ceilDiv(uint64_t value, uint64_t by) { return (value + by - 1) / by; }

// The rows a tiled plane fetches at once (y_min_scanlines), unrotated and at 32 bits a pixel.
inline constexpr uint32_t kTileRows = 4;

struct Parameters {
  uint32_t bytesPerPixel = 4;
  uint32_t rate = 0;
  uint32_t total = 0;
  bool tiled = false;
  uint64_t perLine = 0;     // plane_blocks_per_line, 16.16
  uint64_t tileMinimum = 0; // y_tile_minimum, 16.16: what kTileRows rows take
  uint32_t lineTime = 0;    // in microseconds, rounded up
  uint32_t lineBytes = 0;
};

constexpr Parameters parameters(uint32_t width, const Picture &picture, bool tiled) {
  Parameters result;
  result.rate = picture.pixelClockKhz;
  result.total = picture.horizontalTotal;
  result.tiled = tiled;
  result.lineBytes = width * result.bytesPerPixel;
  if (tiled) {
    // A tiled plane's rows in blocks, from the first column (no panning adds one on display 30),
    // shared out over the rows fetched together.
    auto blocks = ceilDiv(uint64_t{result.lineBytes} * kTileRows, kBlockBytes);
    result.perLine = ceilDiv(blocks << 16, kTileRows);
  } else {
    // A linear plane's line takes a block more than it fills.
    result.perLine = (ceilDiv(result.lineBytes, kBlockBytes) + 1) << 16;
  }
  result.tileMinimum = kTileRows * result.perLine;
  result.lineTime = static_cast<uint32_t>(ceilDiv(uint64_t{result.total} * 1000, result.rate));
  return result;
}

struct Level {
  bool enabled = false;
  bool autoMinimum = false;
  uint32_t blocks = 0;
  uint32_t lines = 0;
  uint32_t minimumDdb = kUnusable;
};

// skl_compute_plane_wm, for display 30: a tiled plane's method 2 never below what its fetched rows
// take; a linear one's method 2 for every latency at least a line long; blocks with no extra one,
// and the level's lines and blocks never below the previous level's.
constexpr Level compute(const Parameters &p, uint32_t latency, const Level &previous,
                        bool autoMinimum) {
  if (!latency) {
    return {};
  }
  uint64_t method1 =
      ceilDiv(uint64_t{latency} * p.rate * p.bytesPerPixel << 16, uint64_t{1000} * kBlockBytes) +
      (1u << 16);
  uint64_t method2 = ceilDiv(uint64_t{latency} * p.rate, uint64_t{p.total} * 1000) * p.perLine;
  uint64_t chosen = method1;
  if (p.tiled) {
    chosen = std::max(method2, p.tileMinimum);
  } else if (((p.bytesPerPixel * p.total / kBlockBytes) < 1) && ((p.lineBytes / kBlockBytes) < 1)) {
    chosen = method2;
  } else if (latency >= p.lineTime) {
    chosen = method2;
  }
  auto blocks = static_cast<uint32_t>(ceilDiv(chosen, 1u << 16));
  blocks = std::max(blocks, static_cast<uint32_t>(ceilDiv(p.perLine, 1u << 16)));
  auto lines = static_cast<uint32_t>(ceilDiv(chosen, p.perLine));
  blocks = std::max(blocks, previous.blocks);
  lines = std::max(lines, previous.lines);
  // The buffer a level needs: a tiled plane's lines rounded up past the next whole fetch, and a
  // linear one's blocks with a tenth more.
  uint32_t minimum = 0;
  if (p.tiled) {
    auto extra = (lines % kTileRows) ? kTileRows * 2 - lines % kTileRows : kTileRows;
    minimum = static_cast<uint32_t>(ceilDiv((lines + extra) * p.perLine, 1u << 16));
  } else {
    minimum = blocks + static_cast<uint32_t>(ceilDiv(blocks, 10));
  }
  if (lines > 255) {
    return {};
  }
  return {.enabled = true,
          .autoMinimum = autoMinimum,
          .blocks = blocks,
          .lines = lines,
          .minimumDdb = std::max(minimum, blocks) + 1};
}

// skl_compute_transition_wm with IPC: the level 0 blocks less one, or for a tiled plane what twice
// its fetched rows take where that is more, plus 14 and one.
constexpr Level transition(const Parameters &p, const Level &level0) {
  auto blocks = level0.blocks - 1;
  if (p.tiled) {
    blocks = std::max(blocks, static_cast<uint32_t>(ceilDiv(2 * p.tileMinimum, 1u << 16)));
  }
  blocks += 14 + 1;
  return {.enabled = true,
          .autoMinimum = false,
          .blocks = blocks,
          .lines = 0,
          .minimumDdb = std::max(level0.minimumDdb, blocks + 1)};
}

constexpr uint32_t encode(const Level &level) {
  return (uint32_t{level.enabled} << 31) | (uint32_t{level.autoMinimum} << 29) |
         ((level.lines & 0x1fff) << 14) | (level.blocks & 0x1fff);
}

constexpr uint32_t field(uint32_t value, unsigned low) { return (value >> low) & 0x1fff; }
} // namespace detail

// The latencies, in microseconds, as Linux takes them from what the display reports: nothing after
// the first zero, never decreasing, and with the memory read latency's 6 microseconds added where
// level 0 reads zero.
constexpr std::array<uint32_t, kLevels> latencies(const Memory &memory) {
  using detail::field;
  std::array<uint32_t, kLevels> latency = {field(memory.latency01, 0), field(memory.latency01, 16),
                                           field(memory.latency23, 0), field(memory.latency23, 16),
                                           field(memory.latency45, 0), field(memory.latency45, 16)};
  for (unsigned level = 1; level < kLevels; ++level) {
    if (!latency[level]) {
      for (auto later = level + 1; later < kLevels; ++later) {
        latency[later] = 0;
      }
      break;
    }
  }
  for (unsigned level = 1; (level < kLevels) && latency[level]; ++level) {
    latency[level] = std::max(latency[level], latency[level - 1]);
  }
  if (!latency[0]) {
    constexpr uint32_t kReadLatency = 6;
    latency[0] = kReadLatency;
    for (unsigned level = 1; (level < kLevels) && latency[level]; ++level) {
      latency[level] += kReadLatency;
    }
  }
  return latency;
}

// How long memory takes to change speed (SAGV), in microseconds, or zero where it has one speed.
constexpr uint32_t sagvBlock(const Memory &memory) {
  auto qgvPoints = (memory.info >> 8) & 0xf;
  return (qgvPoints > 1) ? (memory.sagv & 0x1fff) : 0;
}

// Everything a pipe's one plane and its cursor need in the pipe's `share` of the display buffer.
constexpr Values compute(const Memory &memory, const Picture &picture, const Share &share = {}) {
  using namespace detail;
  Values values;
  auto latency = latencies(memory);
  auto block = sagvBlock(memory);

  // The plane's levels, transition and SAGV watermarks.
  auto plane = parameters(picture.width, picture, picture.tiled);
  std::array<Level, kLevels> levels{};
  Level previous;
  for (unsigned level = 0; level < kLevels; ++level) {
    levels[level] = compute(plane, latency[level], level ? previous : Level{}, true);
    levels[level].autoMinimum = levels[level].enabled && (level == 0);
    previous = levels[level];
  }
  auto trans = transition(plane, levels[0]);
  auto sagv = compute(plane, block ? block + latency[0] : 0, levels[0], true);
  auto sagvTrans = transition(plane, sagv);

  // The cursor's part is what its deepest usable level needs at 256 pixels wide, and 32 blocks at
  // least, or 8 beside other pipes, at the share's end. Its levels are the plane's kind with no
  // automatic minimum, and those past the deepest usable one are disabled as the plane's are.
  auto cursor = parameters(kCursorWidth, picture, false);
  std::array<Level, kLevels> cursorLevels{};
  uint32_t cursorMinimum = 0;
  int cursorDeepest = -1;
  previous = {};
  for (unsigned level = 0; level < kLevels; ++level) {
    auto computed = compute(cursor, latency[level], previous, false);
    previous = computed;
    if (!computed.enabled || (computed.minimumDdb == kUnusable)) {
      break;
    }
    cursorLevels[level] = computed;
    cursorMinimum = computed.minimumDdb;
    cursorDeepest = static_cast<int>(level);
  }
  auto cursorSize = std::max(share.alone ? 32u : 8u, cursorMinimum);
  for (auto level = static_cast<unsigned>(cursorDeepest + 1); level < kLevels; ++level) {
    cursorLevels[level] = {.enabled = false,
                           .autoMinimum = false,
                           .blocks = level ? cursorLevels[level - 1].blocks : 0,
                           .lines = level ? cursorLevels[level - 1].lines : 0,
                           .minimumDdb = 0};
  }
  auto cursorTrans = cursorDeepest >= 0 ? transition(cursor, cursorLevels[0]) : Level{};
  auto cursorSagv = cursorDeepest >= 0
                        ? compute(cursor, block ? block + latency[0] : 0, cursorLevels[0], false)
                        : Level{};
  auto cursorSagvTrans = cursorSagv.enabled ? transition(cursor, cursorSagv) : Level{};
  for (auto *level : {&cursorTrans, &cursorSagv, &cursorSagvTrans}) {
    if (!level->enabled || (level->minimumDdb > cursorSize)) {
      *level = {.enabled = false, .autoMinimum = false, .blocks = 0, .lines = 0, .minimumDdb = 0};
    }
  }

  // The plane takes the rest: enough for the deepest level that fits, and all that is left over.
  auto size = share.size - cursorSize;
  int deepest = kLevels - 1;
  for (; deepest >= 0; --deepest) {
    if (levels[deepest].minimumDdb <= size) {
      break;
    }
  }
  deepest = std::max(deepest, 0);
  uint32_t planeEnd = size;
  for (auto level = static_cast<unsigned>(deepest) + 1; level < kLevels; ++level) {
    levels[level] = {.enabled = false,
                     .autoMinimum = false,
                     .blocks = levels[level - 1].blocks,
                     .lines = levels[level - 1].lines,
                     .minimumDdb = 0};
  }
  for (auto *level : {&trans, &sagv, &sagvTrans}) {
    if (level->minimumDdb > planeEnd) {
      *level = {.enabled = false, .autoMinimum = false, .blocks = 0, .lines = 0, .minimumDdb = 0};
    }
  }

  for (unsigned level = 0; level < kLevels; ++level) {
    values.plane[level] = encode(levels[level]);
  }
  values.transition = encode(trans);
  values.sagv = encode(sagv);
  values.sagvTransition = encode(sagvTrans);
  auto end = share.start + share.size;
  values.buffer = ((share.start + planeEnd - 1) << 16) | share.start;
  values.cursorBuffer = ((end - 1) << 16) | (end - cursorSize);
  for (unsigned level = 0; level < kLevels; ++level) {
    values.cursor[level] = encode(cursorLevels[level]);
  }
  values.cursorTransition = encode(cursorTrans);
  values.cursorSagv = encode(cursorSagv);
  values.cursorSagvTransition = encode(cursorSagvTrans);
  auto minimum = (levels[0].minimumDdb << 16) | sagv.minimumDdb;
  values.minimumBuffer = minimum ? (minimum | (1u << 31)) : 0;

  // The line time, in eighths of a microsecond.
  values.linetime =
      std::min<uint32_t>(static_cast<uint32_t>(ceilDiv(uint64_t{picture.horizontalTotal} * 1000 * 8,
                                                       picture.pixelClockKhz)),
                         0x1ff);
  return values;
}

// How early package C states must wake for the display (LNL_PKG_C_LATENCY): the deepest level's
// latency rounded up to a whole number of `linetime`, the longest of the lit pipes', as
// Wa_22020299601 asks; or none, with `linetime` zero, where a pipe's variable refresh leaves no
// line time to round to.
constexpr uint32_t packageLatency(const Memory &memory, uint32_t linetime) {
  constexpr uint32_t kNone = 0x1fff;
  auto latency = latencies(memory)[kLevels - 1];
  auto line = static_cast<uint32_t>(detail::ceilDiv(linetime, 8));
  return (line && latency) ? static_cast<uint32_t>(detail::ceilDiv(latency, line) * line) : kNone;
}

// The bus for the CD clock and its PLL's VCO, at which the memory clock runs over a ratio: joined
// into one for the pipe `joined`, whose DBUF trackers count twice the ratio, or not joined, for
// several pipes, pipe C alone, or none.
constexpr Bus bus(uint32_t cdclkKhz, uint32_t vcoKhz, std::optional<unsigned> joined) {
  auto ratio = static_cast<uint32_t>(detail::ceilDiv(vcoKhz, cdclkKhz));
  constexpr uint32_t kPowerRequest = 1u << 31;
  constexpr uint32_t kPowerState = 1u << 30;
  constexpr uint32_t kTrackerState = 8u << 19;
  constexpr uint32_t kJoin = 1u << 31;
  constexpr uint32_t kHash1x4 = 1u << 30;
  constexpr uint32_t kThrottleMask = 7u << 13;
  Bus bus;
  bus.dbuf = kPowerRequest | kPowerState | kTrackerState | ((ratio * (joined ? 2 : 1) - 1) << 16);
  bus.mbus =
      (joined ? (kJoin | kHash1x4 | pipeSelect(*joined)) : kPipeSelectMask) | ((ratio - 1) << 13);
  bus.mbusMask = kJoin | kHash1x4 | kPipeSelectMask | kThrottleMask;
  bus.dbox = (2u << 5) | (16u << 20) | (1u << 17) | (1u << 16) | (joined ? 12u : 8u) | (0xau << 8);
  return bus;
}

// The lit pipe the MBUS is joined for, of the pipes `lit` counts a bit each: A or B alone.
constexpr std::optional<unsigned> joinedPipe(unsigned lit) {
  return (lit == 0b001) ? std::optional(0u) : (lit == 0b010) ? std::optional(1u) : std::nullopt;
}

// How the lit pipes, by the width of each's picture or zero for a dark one, share the display
// buffer (adlp_allowed_dbufs): A or B alone all of it; otherwise A the first half, and B and C the
// second, in proportion to their widths. Lighting a pipe only ever shrinks the others' shares in
// place, and darkening one only grows them, so no two overlap on the way.
template <size_t kPipes>
constexpr std::array<Share, kPipes> shares(const std::array<uint32_t, kPipes> &widths) {
  static_assert(kPipes == 3);
  constexpr uint32_t kHalf = kBufferBlocks / 2;
  unsigned lit = 0;
  unsigned count = 0;
  for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
    lit |= widths[pipe] ? (1u << pipe) : 0;
    count += widths[pipe] ? 1 : 0;
  }
  std::array<Share, kPipes> result{};
  if (joinedPipe(lit)) {
    return result;
  }
  auto alone = count == 1;
  auto split = (widths[1] && widths[2])
                   ? static_cast<uint32_t>(uint64_t{kHalf} * widths[1] / (widths[1] + widths[2]))
               : widths[1] ? kHalf
                           : 0;
  result[0] = {.start = 0, .size = kHalf, .alone = alone};
  result[1] = {.start = 0, .size = split, .alone = alone};
  result[2] = {.start = split, .size = kHalf - split, .alone = alone};
  return result;
}
} // namespace desktop::intel_gpu::watermarks
