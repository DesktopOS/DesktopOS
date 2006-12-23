/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Desktop Graphics Library
* Desktop Core Library
****************************************/

#ifndef GRAPHICS_H_1321C27
#define GRAPHICS_H_1321C27

#include <desktop.h>

namespace Desktop
{
	Status DrawLine(int topLeftX, int topLeftY, int bottomRightX, int bottomRightY, int color = 0, int width = 1);
	Status DrawPixel(int x, int y, int color);
	unsigned* GetFramebuffer();
	Status SetGraphicsMode(int width, int height);
}

#endif
