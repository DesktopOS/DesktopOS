/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel framebuffer console
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/commandline.h>
#include <kernel/console.h>
#include <kernel/processor.h>

namespace desktop::kernel {
namespace {

// All static, nothing allocated: this must work before the page database exists, and during a
// panic, when the heap may be the cause.
struct {
  volatile uint8_t *scanout;
  FramebufferLayout layout;
  unsigned columns;
  unsigned rows;
  unsigned column;
  unsigned row;
  unsigned scale;
  uint32_t foreground;
  uint32_t background;

  // Whether ordinary output is drawn: only with the keepconsole boot option. Otherwise the screen
  // keeps the loader's splash, and only a panic draws.
  bool drawing;

  // Whether a display driver has taken the screen, which stops ordinary output. Never set with
  // keepconsole.
  bool released;
} Console;

// A channel value shifted into its mask's position. The mask is contiguous and its lowest set bit
// gives the shift, as FramebufferLayout::valid has checked.
uint32_t channel(uint32_t mask, uint8_t value) {
  if (!mask) {
    return 0;
  }

  unsigned shift = 0;
  while (!((mask >> shift) & 1)) {
    ++shift;
  }

  // Scaled to the most the mask holds, which is less than a byte's on a 16-bit screen and more on
  // one with 10 bits a channel.
  auto most = mask >> shift;
  return static_cast<uint32_t>((uint64_t{value} * most + 127) / 255) << shift;
}

uint32_t pack(const FramebufferLayout &layout, uint8_t red, uint8_t green, uint8_t blue) {
  return channel(layout.redMask, red) | channel(layout.greenMask, green) |
         channel(layout.blueMask, blue);
}

// Writes a run of pixels, which is what every caller has: a scaled glyph row or a span of one
// color. Writing whole words where the format allows is the main optimization: a scaled glyph is
// thousands of pixels, and the scanout is uncached or write-combining, so a per-byte loop would
// cost more than everything else the console does.
void writeRun(unsigned x, unsigned y, const uint32_t *values, unsigned count) {
  auto *at = Console.scanout + static_cast<uint64_t>(y) * Console.layout.stride +
             static_cast<uint64_t>(x) * Console.layout.bytesPerPixel;

  if (Console.layout.bytesPerPixel == 4) {
    auto *words = reinterpret_cast<volatile uint32_t *>(at);
    for (unsigned i = 0; i < count; ++i) {
      words[i] = values[i];
    }

    return;
  }

  for (unsigned i = 0; i < count; ++i) {
    for (unsigned byte = 0; byte < Console.layout.bytesPerPixel; ++byte) {
      at[byte] = static_cast<uint8_t>(values[i] >> (byte * 8));
    }

    at += Console.layout.bytesPerPixel;
  }
}

void fillCell(unsigned column, unsigned row, uint32_t value) {
  uint32_t line[kConsoleGlyphWidth * kConsoleMaxScale];
  auto width = kConsoleGlyphWidth * Console.scale;
  auto height = kConsoleGlyphHeight * Console.scale;
  for (unsigned x = 0; x < width; ++x) {
    line[x] = value;
  }

  for (unsigned y = 0; y < height; ++y) {
    writeRun(column * width, row * height + y, line, width);
  }
}

// Fills a span of one row with one color, in chunks so the source run stays on the stack.
void fillSpan(unsigned x, unsigned y, unsigned count, uint32_t value) {
  uint32_t chunk[64];
  for (auto &entry : chunk) {
    entry = value;
  }

  while (count) {
    auto length = count < 64 ? count : 64;
    writeRun(x, y, chunk, length);
    x += length;
    count -= length;
  }
}

void clearRow(unsigned row) {
  for (unsigned column = 0; column < Console.columns; ++column) {
    fillCell(column, row, Console.background);
  }
}

void drawGlyph(char c, unsigned column, unsigned row) {
  auto index = static_cast<unsigned char>(c);
  if (index < kConsoleFirstGlyph || index >= kConsoleFirstGlyph + kConsoleGlyphCount) {
    index = '?';
  }

  const auto *glyph = ConsoleFont[index - kConsoleFirstGlyph];
  auto left = column * kConsoleGlyphWidth * Console.scale;
  auto top = row * kConsoleGlyphHeight * Console.scale;

  for (unsigned y = 0; y < kConsoleGlyphHeight; ++y) {
    // Scale the row once, then write it to each row it covers.
    uint32_t line[kConsoleGlyphWidth * kConsoleMaxScale];
    unsigned width = 0;
    for (unsigned x = 0; x < kConsoleGlyphWidth; ++x) {
      auto value = (glyph[y] & (0x80u >> x)) ? Console.foreground : Console.background;
      for (unsigned dx = 0; dx < Console.scale; ++dx) {
        line[width++] = value;
      }
    }

    for (unsigned dy = 0; dy < Console.scale; ++dy) {
      writeRun(left, top + y * Console.scale + dy, line, width);
    }
  }
}

// Writes one character without the final fence, so drawing a character (even a tab's worth of
// spaces) fences once.
void put(char c);

// Advances to the next line, clearing ahead of it so the newest text is not mistaken for the
// oldest. Wraps rather than scrolls; see the header.
void newline() {
  Console.column = 0;
  if (++Console.row >= Console.rows) {
    Console.row = 0;
  }

  if (!PanicInProgress.load(std::memory_order_relaxed)) {
    clearRow(Console.row);
    clearRow((Console.row + 1) % Console.rows);
  }
}

void put(char c) {
  if (c == '\n') {
    newline();
    return;
  }

  if (c == '\r') {
    Console.column = 0;
    return;
  }

  if (c == '\t') {
    do {
      put(' ');
    } while (Console.column % 8);
    return;
  }

  if (Console.column >= Console.columns) {
    newline();
  }

  drawGlyph(c, Console.column++, Console.row);
}
} // namespace

void consoleInitialize(void *scanout, const FramebufferLayout &layout) {
  if (!scanout || !layout.valid(static_cast<uint64_t>(layout.stride) * layout.height)) {
    return;
  }

  auto moved = Console.columns && Console.rows;
  Console.scanout = static_cast<volatile uint8_t *>(scanout);
  Console.layout = layout;

  // Scale glyphs to be readable: unscaled 8x16 text on a 1080p laptop panel is under two
  // millimeters tall.
  Console.scale = layout.height / 540;
  if (!Console.scale) {
    Console.scale = 1;
  } else if (Console.scale > kConsoleMaxScale) {
    Console.scale = kConsoleMaxScale;
  }

  Console.columns = layout.width / (kConsoleGlyphWidth * Console.scale);
  Console.rows = layout.height / (kConsoleGlyphHeight * Console.scale);
  if (Console.columns > kConsoleMaxColumns) {
    Console.columns = kConsoleMaxColumns;
  }

  if (Console.rows > kConsoleMaxRows) {
    Console.rows = kConsoleMaxRows;
  }

  if (!Console.columns || !Console.rows) {
    Console.scanout = nullptr;
    return;
  }

  // The default desktop color (the Standard scheme's in library/ui/appearance.json), so the screen
  // does not change color between the console and the compositor. White rather than gray text
  // keeps enough contrast against it.
  Console.foreground = pack(layout, 0xff, 0xff, 0xff);
  Console.background = pack(layout, 0x27, 0x31, 0x3b);
  Console.drawing = commandLineNumber("keepconsole", 0) != 0;

  // Remapping the same display keeps the cursor and contents; a new mapping starts clean. The
  // first clear covers the whole screen, not just the cell grid, so the margins the grid leaves
  // are not whatever the firmware left there. Without keepconsole the screen is the loader's
  // splash, which stays until the compositor's first frame.
  if (moved) {
    return;
  }

  Console.column = 0;
  Console.row = 0;
  if (Console.drawing) {
    for (unsigned y = 0; y < layout.height; ++y) {
      fillSpan(0, y, layout.width, Console.background);
    }

    completeWrites();
  }
}

void consoleUnmap() { Console.scanout = nullptr; }

void consolePut(char c) {
  if (!Console.scanout || !Console.drawing || Console.released) {
    return;
  }

  put(c);

  // The scanout is write-combining, so drawn pixels are not visible until the buffers are drained.
  // Nothing else here would drain them, and a line would appear to stop partway.
  completeWrites();
}

void consolePanicBegin() {
  if (!Console.scanout) {
    return;
  }

  // Whatever took the display no longer matters, and neither does the splash.
  Console.drawing = true;
  Console.released = false;
  Console.foreground = pack(Console.layout, 0xff, 0xff, 0xff);
  Console.background = pack(Console.layout, 0x00, 0x00, 0x80);
  Console.column = 0;
  Console.row = 0;
}

void consoleRelease() {
  // On a machine without a serial port, this screen is the only way to see kernel output, so a
  // boot that stalls after the display driver takes over would look dead. The keepconsole boot
  // option keeps drawing: the driver and kernel then draw over each other, which is the price of
  // seeing anything, and why it is off by default.
  if (commandLineNumber("keepconsole", 0)) {
    return;
  }

  Console.released = true;
}
} // namespace desktop::kernel
