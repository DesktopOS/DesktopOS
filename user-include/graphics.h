/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Desktop Graphics Library
 * Desktop Core Library
 ****************************************/

#ifndef GRAPHICS_H_1321C27
#define GRAPHICS_H_1321C27

#include <desktop.h>

namespace Desktop {
Status DrawBitmap(const char *bitmap, unsigned size, int x = 0, int y = 0);
Status DrawLine(int topLeftX, int topLeftY, int bottomRightX, int bottomRightY, int color = 0);
Status DrawPixel(int x, int y, int color);
Status DrawRectangle(int x0, int y0, int x1, int y1, int color, int fillColor = -1);
unsigned *GetFramebuffer();
Status FillRectangle(int x0, int y0, int x1, int y1, int color);
Status SetGraphicsMode(int width, int height);
} // namespace Desktop

#endif
