/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   VGA text mode console
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/port.h>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/console.h>
#include <kernel/debug.h>
#include <kernel/processor.h>

namespace desktop::kernel::console {

constexpr unsigned kColumns = 80;
constexpr unsigned kRows = 25;
constexpr unsigned kCells = kColumns * kRows;

// The higher-half mapping of the text framebuffer at physical 0xb8000, which memory/init.cpp
// establishes as part of building the kernel page tables.
static uint16_t *const kFrameBuffer = reinterpret_cast<uint16_t *>(0xffffffff800b8000);

// Held shifted into the attribute byte's high nibble, which is where a background lives.
static uint16_t BackgroundColor;
static Color ForegroundColor;
static bool Initialized;
static unsigned X;
static unsigned Y;

static void writeChar(char chr);

void clearScreen() {
  setBackgroundColor(Color::kBlack);
  setForegroundColor(Color::kWhite);

  auto filler = static_cast<uint16_t>(' ') | BackgroundColor;
  for (unsigned i = 0; i < kCells; ++i) {
    kFrameBuffer[i] = filler;
  }

  setCursorPosition(0, 0);
}

// Called as soon as the framebuffer is mapped, so that everything printf emits from there on
// reaches the screen rather than only the serial port.
void initialize() {
  clearScreen();
  Initialized = true;
}

bool isInitialized() { return Initialized; }

void setBackgroundColor(Color color) { BackgroundColor = static_cast<unsigned>(color) << 4; }

void setCursorPosition(unsigned x, unsigned y) {
  if ((x >= kColumns) || (y >= kRows)) {
    throw OutOfBoundsException();
  }

  X = x;
  Y = y;

  uint16_t position = y * kColumns + x;

  writePort8(0x03d4, 0xf);
  writePort8(0x03d5, static_cast<uint8_t>(position));
  writePort8(0x03d4, 0xe);
  writePort8(0x03d5, static_cast<uint8_t>(position >> 8));
}

void setForegroundColor(Color color) { ForegroundColor = color; }

void write(const char *buffer, size_t length) {
  for (size_t i = 0; i < length; ++i) {
    writeChar(buffer[i]);
  }

  // Everything the screen shows goes out the serial port as well. This is the one place every
  // console write passes through -- kernel printf and the write system call both end up here -- so
  // mirroring here is what makes a boot something that can be captured and searched rather than
  // read off a text mode screen.
  debugWrite(buffer, length);
}

void writeChar(char chr) {
  auto pChar = kFrameBuffer + (Y * kColumns + X);

  switch (chr) {
  case '\n':
    X = 0;
    ++Y;
    break;

  case '\r':
    X = 0;
    break;

  case 8:
    if (X == 0) {
      if (Y > 0) {
        --Y;
        X = kColumns - 1;
        *(pChar - 1) =
            static_cast<uint16_t>(BackgroundColor) | static_cast<uint16_t>(ForegroundColor) | ' ';
      }
    } else {
      --X;
      *(pChar - 1) =
          static_cast<uint16_t>(BackgroundColor) | static_cast<uint16_t>(ForegroundColor) | ' ';
    }
    break;

  default:
    ++X;
    *pChar = static_cast<uint16_t>(BackgroundColor) | static_cast<uint16_t>(ForegroundColor) | chr;
  }

  // Wrap to the next line.
  if (X >= kColumns) {
    X = 0;
    ++Y;
  }

  // Shift the screen up and clear the last line.
  if (Y >= kRows) {
    Y = kRows - 1;
    for (unsigned i = 0; i < kCells - kColumns; ++i) {
      kFrameBuffer[i] = kFrameBuffer[i + kColumns];
    }
    for (unsigned i = kCells - kColumns; i < kCells; ++i) {
      kFrameBuffer[i] = ' ';
    }
  }

  setCursorPosition(X, Y);
}

// The panic console, moved here from kernel/kernel/panic.cpp: the address it writes to is the PC's
// text-mode framebuffer, and a kernel that panics on a board without one should say so through
// whatever that board does have. It deliberately shares no state with the console above -- not its
// cursor, not its colours, not its lock -- because a panic can arrive with any of them half
// written.
//
// White on red, and the screen is cleared to red on the first call, which is what makes a panic
// unmistakable from across a room. Every character also goes out the debug port, because the
// framebuffer is not always somewhere anyone is looking -- QEMU is run with -display none, and a
// banner painted into memory nobody reads is a panic that reports itself nowhere.
void panicWrite(const char *message) {
  static unsigned x;
  static unsigned y;
  static bool cleared;

  if (!cleared) {
    cleared = true;
    for (unsigned i = 0; i < kCells; ++i) {
      kFrameBuffer[i] = ' ' | 0x4000;
    }
  }

  machineDebugPut('\r');
  machineDebugPut('\n');

  for (; *message; ++message) {
    // Straight to the port rather than through debugWrite, which takes a lock. The machine may be
    // in any condition at all by the time this runs, that lock included.
    if (*message == '\n') {
      machineDebugPut('\r');
    }

    machineDebugPut(*message);

    if (*message == '\n') {
      x = 0;
      ++y;
    } else {
      if (y < kRows && x < kColumns) {
        kFrameBuffer[y * kColumns + x] = *message | 0x4f00;
      }
      ++x;
    }

    if (x >= kColumns) {
      x = 0;
      ++y;
    }
  }
}
} // namespace desktop::kernel::console
