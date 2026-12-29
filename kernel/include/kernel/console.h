/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// Points the console at a scanout. Safe to call twice: boot maps the scanout once before the
// kernel's address space exists and again afterwards, and the second call keeps what is on screen.
//
// Draws nothing unless the keepconsole boot option is set, leaving the loader's splash on screen;
// with it, clears the screen to the desktop color. Reads the command line, so it must be set first.
//
// Does nothing for a layout it cannot draw, leaving the console disabled rather than writing into
// memory that is not a framebuffer.
void consoleInitialize(void *scanout, const FramebufferLayout &layout);

// Draws nothing until consoleInitialize is called again, for while no mapping reaches the scanout.
void consoleUnmap();

// Draws one character at the cursor. Takes no lock, allocates nothing, and works at any interrupt
// level, since panics call it directly. Returns immediately if there is no console, or if neither
// keepconsole nor a panic has asked for output.
//
// Wraps to the first row rather than scrolling: scrolling means either reading back scanout (very
// slow from write-combining memory) or repainting every cell, neither of which belongs on the fault
// reporting path. Normal output clears the two rows ahead of the cursor; panic output only
// overwrites cells it prints.
void consolePut(char c);

// Reclaims the console for panic output, with or without keepconsole, and resets the cursor. The
// first write draws the reason immediately, without clearing rows first, so it lands over whatever
// is on screen.
void consolePanicBegin();

// Stops ordinary output, unless keepconsole is set. Called when a display driver takes the display,
// since two writers on one scanout produce garbage. Panics still draw, since no user space remains
// by then.
void consoleRelease();
} // namespace desktop::kernel
