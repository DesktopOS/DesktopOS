/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * System call
 * Desktop Core Library
 ****************************************/

#include <graphics.h>
using namespace Desktop;

Device *fbdev;
unsigned *fb;
int width, height;

Status Desktop::DrawPixel(int x, int y, int color) {
  if (x >= width || y >= height)
    return OUT_OF_RANGE;
  if (fb) {
    fb[y * width + x] = color;
    return STATUS_OK;
  } else
    return DEVICE_ERROR;
}

unsigned *Desktop::GetFramebuffer() { return fb; }

Status Desktop::SetGraphicsMode(int w, int h) {
  fbdev = (Device *)Open("/System/Devices/Framebuffer");
  if (!fbdev) {
    CreateDriver("/Boot Disk/Desktop/Drivers/VMWareGraphics");
    fbdev = (Device *)Open("/System/Devices/Framebuffer");
    if (!fbdev)
      return DEVICE_ERROR;
  }

  fbdev->Control(VIDEO_SET_GRAPHICS_MODE, w, h);
  fb = (unsigned *)fbdev->Control(VIDEO_GET_FRAMEBUFFER_ADDRESS);
  width = w;
  height = h;
  return static_cast<Status>(fbdev->Control(VIDEO_FILL_SCREEN, 0));
}
