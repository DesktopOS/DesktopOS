/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Bitmap graphics support
* Desktop Core Library
****************************************/

#include <graphics.h>
#include <stdlib.h>
#include <stdio.h>
using namespace Desktop;

#define PLOT(x,y,c)		fb[y*width + x] = c

extern Device* fbdev;
extern unsigned* fb;
extern unsigned width, height;


Status Desktop::DrawBitmap(const char* bitmap, int size, int x, int y)
{
	if (size < 58)
		return INVALID_IMAGE;

	if (bitmap[0] != 'B' || bitmap[1] != 'M')
		return INVALID_IMAGE;

	unsigned s = EndianFlip(bitmap + 2);
	if (s > size)
		return INVALID_IMAGE;

	unsigned w = EndianFlip(bitmap + 18);
	unsigned h = EndianFlip(bitmap + 22);
	unsigned depth = EndianFlip16(bitmap + 28);

	if (((x + w) > width) || ((y + h) > height))
		return OUT_OF_RANGE;		

	int i = 54;
	if (depth == 24)
	{
		for (int sy = y + h - 1; sy >= y; sy--)
		{
			for (int sx = x; sx < (x + w); sx++)
			{
				unsigned pix = EndianFlip24(bitmap + i);
				PLOT(sx, sy, pix);
				i += 3;
			}
		}
	}
	else if (depth == 16)
	{
		for (int sx = x; sx < w + x; sx++)
		{
			for (int sy = y; sy < y + h; sy++)
			{
				unsigned short pix16 = EndianFlip16(bitmap + i);
				unsigned pix = (pix16 & 0x1f) << 3;
				pix = (pix16 & 0x7e0) << 5;
				pix = (pix16 & 0xf800) << 8;
				PLOT(sx, sy, pix);
				i += 2;
			}
		}
	}
	else
		return INVALID_IMAGE;

	return OK;
}
