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
	//unsigned* frame = GetFramebuffer();
	/*FillRectangle(0, 0, 800, 600, 0x3a6ea5);
	DrawRectangle(100, 100, 700, 500, 0x808080, 0xd4d0c8);
	DrawRectangle(101, 101, 699, 130, 0x0a246a, 0x0a246a);

	int img[] = {0xFF0000, 0xFF0000, 0xFF0000, 0xFF0000,
				0x00ff00, 0x00ff00, 0x00ff00, 0x00ff00,
				0x0000ff, 0x0000ff, 0x0000ff, 0x0000ff};*/

	Object* img = Open("/Boot Disk/tulips.bmp");
	int size = img->GetSize();
	char* buf = new char[size];
	img->Read(buf, size);
	DrawBitmap(buf, size, 200, 150);

	//Copy(buf, frame, 320000);
	
	//Object* fb = Open("/System/Devices/Framebuffer");
	//fb->Write(buf, 160000, 320000);
}
