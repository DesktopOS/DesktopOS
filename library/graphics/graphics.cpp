/****************************************
* Muon Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* System call
* Muon Core Library
****************************************/

#include <graphics.h>
using namespace Muon;

Device* fbdev;
unsigned* fb;
int width, height;

Status Muon::DrawPixel(int x, int y, int color)
{
	if (x >= width || y >= height)
		return OUT_OF_RANGE;
	if (fb)
	{
		fb[y * width + x] = color;
		return STATUS_OK;
	}
	else
		return DEVICE_ERROR;
}

unsigned* Muon::GetFramebuffer()
{
	return fb;
}

Status Muon::SetGraphicsMode(int w, int h)
{
	fbdev = (Device*)Open("/System/Devices/Framebuffer");
	if (!fbdev)
	{
		CreateDriver("/Boot Disk/Muon/Drivers/VMWareGraphics");
		fbdev = (Device*)Open("/System/Devices/Framebuffer");
		if (!fbdev)
			return DEVICE_ERROR;
	}

	fbdev->Control(VIDEO_SET_GRAPHICS_MODE, w, h);
	fb = (unsigned*)fbdev->Control(VIDEO_GET_FRAMEBUFFER_ADDRESS);
	width = w;
	height = h;
	return static_cast<Status>(fbdev->Control(VIDEO_FILL_SCREEN, 0));
}
