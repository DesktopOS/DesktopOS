/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* System call
* Desktop Core Library
****************************************/

#include <graphics.h>
#include <stdlib.h>
using namespace Desktop;

#define PLOT(x,y,c)		fb[y*width + x] = c

extern Device* fbdev;
extern unsigned* fb;
extern unsigned width, height;

void swap(int& x, int& y)
{
	int z = x;
	x = y;
	y = z;
}

Status Desktop::DrawLine(int x0, int y0, int x1, int y1, int color)
{
	bool steep = abs(y1 - y0) > abs(x1 - x0);
    if (steep)
	{
		swap(x0, y0);
		swap(x1, y1);
	}
	if (x0 > x1)
	{
		swap(x0, x1);
        swap(y0, y1);
	}
    int deltax = x1 - x0;
    int deltay = abs(y1 - y0);
    int error = 0;
    int ystep;
    int y = y0;
    if (y0 < y1)
		ystep = 1;
	else
		ystep = -1;
	for (int x=x0; x<x1; x++)
	{
		if (steep)
			PLOT(y,x,color);
		else
			PLOT(x,y,color);
        error += deltay;
        if (2*error >= deltax)
		{
			y += ystep;
            error -= deltax;
		}
	}

	return OK;
}
