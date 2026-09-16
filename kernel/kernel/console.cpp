/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel framebuffer console
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/commandline.h>
#include <kernel/console.h>
#include <kernel/processor.h>

namespace desktop::kernel {
namespace {

// All of it in .bss and none of it allocated: this has to work before the page database exists,
// and again during a panic, when the heap is one of the things that may have caused it.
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
  bool released;

  // Whether a display driver asked for the screen, which keepconsole makes a different question
  // from whether it got it. A boot that never reaches a display driver never sets this, and that is
  // worth being able to tell apart from one that reached it and stopped afterwards.
  bool releaseRequested;
} Console;

// A channel's value packed where its mask wants it. The mask is contiguous and its lowest set bit
// says how far to shift, which FramebufferLayout::valid has already checked.
uint32_t channel(uint32_t mask, uint8_t value) {
  if (!mask) {
    return 0;
  }

  unsigned shift = 0;
  while (!((mask >> shift) & 1)) {
    ++shift;
  }

  // The mask's width says how much of the byte survives: five bits of red keep the top five.
  unsigned width = 0;
  while ((mask >> (shift + width)) & 1) {
    ++width;
  }

  return static_cast<uint32_t>(value >> (8 - width)) << shift;
}

uint32_t pack(const FramebufferLayout &layout, uint8_t red, uint8_t green, uint8_t blue) {
  return channel(layout.redMask, red) | channel(layout.greenMask, green) |
         channel(layout.blueMask, blue);
}

// A run of pixels, which is what every caller here actually has: a glyph row scaled out, or a span
// of one colour. Writing whole words where the format allows it is most of the difference -- a
// scaled glyph is a few thousand pixels and the scanout is uncached or write combining, so a
// per-byte store loop costs more than everything else the console does put together.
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
    // The row scaled out once, then written to each of the rows it covers.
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

// Where the next line goes, clearing ahead of it so that the newest text is never mistaken for the
// oldest. Wrapping rather than scrolling; see the header.
// The body of consolePut. Separate so that the fence below it happens once for a character however
// many runs drawing it took, including a tab's worth of spaces.
void put(char c);

void newline() {
  Console.column = 0;
  if (++Console.row >= Console.rows) {
    Console.row = 0;
  }

  clearRow(Console.row);
  clearRow((Console.row + 1) % Console.rows);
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

  auto moved = Console.scanout != nullptr;
  Console.scanout = static_cast<volatile uint8_t *>(scanout);
  Console.layout = layout;

  // Glyphs scaled so that text is readable rather than merely present: unscaled, 8x16 on a 1080p
  // laptop panel is under two millimetres tall.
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

  Console.foreground = pack(layout, 0xc0, 0xc0, 0xc0);
  Console.background = pack(layout, 0x00, 0x00, 0x00);

  // Remapping the same display keeps the cursor and what is under it. A first mapping starts clean.
  if (!moved) {
    Console.column = 0;
    Console.row = 0;
    for (unsigned row = 0; row < Console.rows; ++row) {
      clearRow(row);
    }
  }
}

void consolePut(char c) {
  if (!Console.scanout || Console.released) {
    return;
  }

  put(c);

  // The scanout is write combining, so what was drawn is not on screen until the buffers holding it
  // are pushed out. Nothing else here would do it, and a reader would see a line stop part way
  // through -- however much of it happened to have been flushed.
  completeWrites();
}

void consolePanicBegin() {
  if (!Console.scanout) {
    return;
  }

  // Whatever took the display has stopped mattering.
  Console.released = false;
  Console.foreground = pack(Console.layout, 0xff, 0xff, 0xff);
  Console.background = pack(Console.layout, 0x00, 0x00, 0x80);
  // Bound the writes before the panic reason; subsequent lines clear rows as needed.
  for (unsigned row = 0; row < Console.rows && row < 2; ++row) {
    clearRow(row);
  }

  Console.column = 0;
  Console.row = 0;
  completeWrites();
}

void consoleRelease() {
  // A machine with no serial port has nothing to report with but this screen, and everything the
  // kernel says stops here: the display driver takes over and a boot that does not finish looks
  // exactly like one that died. The boot line can ask to keep it. The driver then draws over the
  // kernel and the kernel over the driver, which is the trade for being able to see anything at
  // all, and is why it is off unless asked for.
  Console.releaseRequested = true;

  if (commandLineNumber("keepconsole", 0)) {
    return;
  }

  Console.released = true;
}

bool consoleActive() { return Console.scanout && !Console.released; }

bool consoleHasScanout() { return Console.scanout != nullptr; }

bool consoleHandoverRequested() { return Console.releaseRequested; }
} // namespace desktop::kernel
