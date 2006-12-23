/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Test program
* Desktop Core Application
****************************************/

#include <graphics.h>
using namespace Desktop;

int main(int argc, char* argv[])
{
	SetGraphicsMode(800, 600);
	DrawPixel(300, 300, 0xFFFFFF);
	DrawLine(50, 100, 500, 100, 0x00FFFF);
	DrawLine(50, 100, 50, 500, 0x00FFFF);
	Sleep(10000);
}
