/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * System call
 * Desktop Core Library
 ****************************************/

#include <graphics.h>
#include <stdlib.h>
using namespace Desktop;

#define PLOT(x, y, c) fb[y * width + x] = c

extern Device *fbdev;
extern unsigned *fb;
extern unsigned width, height;

Status Desktop::DrawRectangle(int x0, int y0, int x1, int y1, int color, int fillColor) {
  DrawLine(x0, y0, x0, y1, color);
  DrawLine(x0, y0, x1, y0, color);
  DrawLine(x1, y0, x1, y1, color);
  DrawLine(x0, y1, x1, y1, color);

  if (fillColor >= 0) {
    for (int x = x0 + 1; x < x1; x++) {
      for (int y = y0 + 1; y < y1; y++)
        PLOT(x, y, fillColor);
    }
  }

  return STATUS_OK;
}

Status Desktop::FillRectangle(int x0, int y0, int x1, int y1, int color) {
  for (int x = x0; x < x1; x++) {
    for (int y = y0; y < y1; y++)
      PLOT(x, y, color);
  }

  return STATUS_OK;
}
