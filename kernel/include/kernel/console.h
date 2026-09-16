/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel framebuffer console
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/framebuffer.h>
#include <stdint.h>

namespace desktop::kernel {

// ASCII 0x20 to 0x7e. Anything else prints as the replacement below, so that a stray byte is a
// visible box rather than a hole in a line.
constexpr unsigned kConsoleGlyphWidth = 8;
constexpr unsigned kConsoleGlyphHeight = 16;
constexpr unsigned kConsoleFirstGlyph = 0x20;
constexpr unsigned kConsoleGlyphCount = 0x7f - kConsoleFirstGlyph;

extern const uint8_t ConsoleFont[kConsoleGlyphCount][kConsoleGlyphHeight];

// The cell grid, which bounds what a repaint costs rather than what a panel holds: a 4K screen is
// 33 MB, and clearing one a line at a time is seconds. The console occupies the top left of the
// display and leaves the rest alone.
constexpr unsigned kConsoleMaxColumns = 120;
constexpr unsigned kConsoleMaxRows = 45;

// Glyphs are scaled by whole pixels so that text is legible rather than merely present: unscaled,
// 8x16 on a high-density panel is under two millimetres tall.
constexpr unsigned kConsoleMaxScale = 4;

// Points the console at a scanout. Safe to call twice: boot maps the aperture once before the
// kernel's address space exists and again afterwards, and the second call keeps what is on screen.
//
// Does nothing if the layout is one it cannot draw into, which leaves the console disabled rather
// than writing at computed addresses into memory that is not a framebuffer.
void consoleInitialize(void *scanout, const FramebufferLayout &layout);

// One character, wherever the cursor is. Takes no lock, allocates nothing and is callable at any
// interrupt level, because a panic calls it directly. Returns immediately when there is no console.
//
// Reaching the last row wraps to the first rather than scrolling: scrolling means either reading
// scanout back, which from write-combining memory is extremely slow, or repainting every cell, and
// neither belongs on the path that reports a fault. The two rows ahead of the cursor are cleared,
// so where the newest line is stays obvious.
void consolePut(char c);

// Reclaims the console for panic output, resets the cursor, and clears only the first two rows.
// Further rows are cleared as output reaches them, keeping the initial framebuffer writes bounded.
void consolePanicBegin();

// Stops ordinary output. Called when a display driver takes the display, because two writers to one
// scanout produce neither picture. A panic draws anyway -- at that point there is no user space
// left whose display it could be.
void consoleRelease();

bool consoleActive();

// Whether there is a framebuffer to draw on at all, which is a different question from whether this
// console still owns it. A machine booted with no display has neither.
bool consoleHasScanout();

// Whether a display driver has asked for the screen, which is true even when keepconsole kept it.
// It is how far the boot got, rather than what is on the screen.
bool consoleHandoverRequested();
} // namespace desktop::kernel
