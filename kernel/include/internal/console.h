/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console support (internal)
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
} // namespace desktop::kernel::console
