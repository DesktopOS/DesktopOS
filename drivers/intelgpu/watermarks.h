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

// The display buffer (DBUF) pipe A's planes get, and the watermarks that say how early each level
// of memory power saving must wake to refill it, as Linux's skl_watermark.c computes them on
// display 30 for one pipe with one unscaled, unrotated 32-bit plane, linear or Tile4, and a
// 256-pixel ARGB cursor in its fixed share. Arithmetic only, so it is tested on the build machine
// against the values xe wrote on the XPS 13 (display_test.cpp). See drivers/intelgpu/README.md.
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

// The picture: its pixel clock, line length and width, and the CD clock with the CD clock PLL's
// VCO, which sets the memory clock's ratio.
struct Picture {
  uint32_t pixelClockKhz = 0;
  uint32_t horizontalTotal = 0;
  uint32_t width = 0;
  uint32_t cdclkKhz = 0;
  uint32_t vcoKhz = 0;
  // Variable refresh leaves package C states no line time to round to.
  bool variable = false;
  // The plane's surface is in Tile4, which the display fetches four rows at a time, rather than
  // linear.
  bool tiled = false;
};

// The registers' values.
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
  uint32_t packageC = 0;                  // LNL_PKG_C_LATENCY
  uint32_t dbuf = 0;                      // DBUF_CTL_S0..3, MBUS joined
  uint32_t mbus = 0;                      // MBUS_CTL's fields this sets: join, hashing, throttle
  uint32_t mbusMask = 0;                  // which they are
  uint32_t dbox = 0;                      // PIPE_MBUS_DBOX_CTL
  uint32_t darkDbuf = 0;                  // DBUF_CTL_S0..3 with no pipe on, the MBUS not joined
  uint32_t darkMbus = 0;                  // MBUS_CTL's fields then
  // The latencies, in microseconds, after Linux's adjustments, and the SAGV block time.
  std::array<uint32_t, kLevels> latencies{};
  uint32_t sagvBlock = 0;
};

namespace detail {
inline constexpr uint32_t kDbufSize = 4096;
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

// Everything pipe A's one plane needs, as Linux computes it for a pipe that has the whole DBUF
// and the MBUS joined.
constexpr Values compute(const Memory &memory, const Picture &picture) {
  using namespace detail;
  Values values;

  // The latencies, sanitized as Linux does: nothing after the first zero, never decreasing, and
  // with the memory read latency's 6 microseconds added where level 0 reads zero.
  auto &latency = values.latencies;
  latency = {field(memory.latency01, 0),  field(memory.latency01, 16), field(memory.latency23, 0),
             field(memory.latency23, 16), field(memory.latency45, 0),  field(memory.latency45, 16)};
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
  auto qgvPoints = (memory.info >> 8) & 0xf;
  values.sagvBlock = (qgvPoints > 1) ? (memory.sagv & 0x1fff) : 0;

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
  auto sagv = compute(plane, values.sagvBlock ? values.sagvBlock + latency[0] : 0, levels[0], true);
  auto sagvTrans = transition(plane, sagv);

  // The cursor's share is what its deepest usable level needs at 256 pixels wide, and 32 blocks
  // at least, at the DBUF's end. Its levels are the plane's kind with no automatic minimum, and
  // those past the deepest usable one are disabled as the plane's are.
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
  auto cursorSize = std::max(32u, cursorMinimum);
  for (auto level = static_cast<unsigned>(cursorDeepest + 1); level < kLevels; ++level) {
    cursorLevels[level] = {.enabled = false,
                           .autoMinimum = false,
                           .blocks = level ? cursorLevels[level - 1].blocks : 0,
                           .lines = level ? cursorLevels[level - 1].lines : 0,
                           .minimumDdb = 0};
  }
  auto cursorTrans = cursorDeepest >= 0 ? transition(cursor, cursorLevels[0]) : Level{};
  auto cursorSagv = cursorDeepest >= 0
                        ? compute(cursor, values.sagvBlock ? values.sagvBlock + latency[0] : 0,
                                  cursorLevels[0], false)
                        : Level{};
  auto cursorSagvTrans = cursorSagv.enabled ? transition(cursor, cursorSagv) : Level{};
  for (auto *level : {&cursorTrans, &cursorSagv, &cursorSagvTrans}) {
    if (!level->enabled || (level->minimumDdb > cursorSize)) {
      *level = {.enabled = false, .autoMinimum = false, .blocks = 0, .lines = 0, .minimumDdb = 0};
    }
  }

  // The plane takes the rest: enough for the deepest level that fits, and all that is left over.
  auto size = kDbufSize - cursorSize;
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
  values.buffer = ((planeEnd - 1) << 16) | 0;
  values.cursorBuffer = ((kDbufSize - 1) << 16) | (kDbufSize - cursorSize);
  for (unsigned level = 0; level < kLevels; ++level) {
    values.cursor[level] = encode(cursorLevels[level]);
  }
  values.cursorTransition = encode(cursorTrans);
  values.cursorSagv = encode(cursorSagv);
  values.cursorSagvTransition = encode(cursorSagvTrans);
  auto minimum = (levels[0].minimumDdb << 16) | sagv.minimumDdb;
  values.minimumBuffer = minimum ? (minimum | (1u << 31)) : 0;

  // The line time in eighths of a microsecond, and the package C latency rounded up to a whole
  // number of lines, as Wa_22020299601 asks, or none where variable refresh leaves no line time.
  values.linetime =
      std::min<uint32_t>(static_cast<uint32_t>(ceilDiv(uint64_t{picture.horizontalTotal} * 1000 * 8,
                                                       picture.pixelClockKhz)),
                         0x1ff);
  auto packageLatency = latency[kLevels - 1];
  auto packageLine = picture.variable ? 0 : static_cast<uint32_t>(ceilDiv(values.linetime, 8));
  values.packageC = (packageLine && packageLatency)
                        ? static_cast<uint32_t>(ceilDiv(packageLatency, packageLine) * packageLine)
                        : 0x1fff;

  // The memory clock runs at the CD clock PLL's VCO over a ratio; with the MBUS joined, the DBUF's
  // trackers count twice it.
  auto ratio = static_cast<uint32_t>(ceilDiv(picture.vcoKhz, picture.cdclkKhz));
  constexpr uint32_t kPowerRequest = 1u << 31;
  constexpr uint32_t kPowerState = 1u << 30;
  constexpr uint32_t kTrackerState = 8u << 19;
  values.dbuf = kPowerRequest | kPowerState | kTrackerState | ((ratio * 2 - 1) << 16);
  constexpr uint32_t kJoin = 1u << 31;
  constexpr uint32_t kHash1x4 = 1u << 30;
  constexpr uint32_t kPipeSelectMask = 7u << 26;
  constexpr uint32_t kThrottleMask = 7u << 13;
  values.mbus = kJoin | kHash1x4 | (0u << 26) | ((ratio - 1) << 13);
  values.mbusMask = kJoin | kHash1x4 | kPipeSelectMask | kThrottleMask;
  values.dbox = (2u << 5) | (16u << 20) | (1u << 17) | (1u << 16) | 12 | (0xau << 8);
  values.darkDbuf = kPowerRequest | kPowerState | kTrackerState | ((ratio - 1) << 16);
  values.darkMbus = kPipeSelectMask | ((ratio - 1) << 13);
  return values;
}
} // namespace desktop::intel_gpu::watermarks
