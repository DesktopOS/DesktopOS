/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <desktop/types.h>

namespace desktop::kernel::console {
void clearScreen();
void initialize();
bool isInitialized();
void setBackgroundColor(Color color);
void setCursorPosition(unsigned x, unsigned y);
void setForegroundColor(Color color);
void write(const char *buffer, size_t length);

// What a panic prints on, which is not the same device as write(). It takes no locks, allocates
// nothing, and consults no state that the fault might have been raised in the middle of changing --
// the machine it is running on may be in any condition at all, and a panic that cannot report
// itself is worth less than the fault that caused it. Never returns to normal console operation.
void panicWrite(const char *message);
} // namespace desktop::kernel::console
