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

// Covers ASCII 0x20 to 0x7e. Other bytes print as the replacement glyph below, so a stray byte
// shows as a visible box.
constexpr unsigned kConsoleGlyphWidth = 8;
constexpr unsigned kConsoleGlyphHeight = 16;
constexpr unsigned kConsoleFirstGlyph = 0x20;
constexpr unsigned kConsoleGlyphCount = 0x7f - kConsoleFirstGlyph;

extern const uint8_t ConsoleFont[kConsoleGlyphCount][kConsoleGlyphHeight];

// The cell grid's maximum, bounding the cost of a repaint rather than filling the panel: a 4K
// screen is 33 MB, and clearing it line by line takes seconds. The console occupies the top left of
// the display.
constexpr unsigned kConsoleMaxColumns = 120;
constexpr unsigned kConsoleMaxRows = 45;

// Glyphs are scaled by whole pixels so text is legible: unscaled 8x16 on a high-density panel is
// under two millimeters tall.
constexpr unsigned kConsoleMaxScale = 4;

// Points the console at a scanout. Safe to call twice: boot maps the aperture once before the
// kernel's address space exists and again afterwards, and the second call keeps what is on screen.
//
// Does nothing for a layout it cannot draw, leaving the console disabled rather than writing into
// memory that is not a framebuffer.
void consoleInitialize(void *scanout, const FramebufferLayout &layout);

// Draws one character at the cursor. Takes no lock, allocates nothing, and works at any interrupt
// level, since panics call it directly. Returns immediately if there is no console.
//
// Wraps to the first row rather than scrolling: scrolling means either reading back scanout (very
// slow from write-combining memory) or repainting every cell, neither of which belongs on the fault
// reporting path. Normal output clears the two rows ahead of the cursor; panic output only
// overwrites cells it prints.
void consolePut(char c);

// Reclaims the console for panic output and resets the cursor. The first write draws the reason
// immediately, without clearing rows first.
void consolePanicBegin();

// Stops ordinary output. Called when a display driver takes the display, since two writers on one
// scanout produce garbage. Panics still draw, since no user space remains by then.
void consoleRelease();

bool consoleActive();

// Whether there is a framebuffer at all, as opposed to whether this console still owns it. Neither
// is true on a machine booted without a display.
bool consoleHasScanout();

// Whether a display driver has requested the screen, true even if keepconsole kept it. Indicates
// how far boot got, not what is on screen.
bool consoleHandoverRequested();
} // namespace desktop::kernel
