/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Test program
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <graphics.h>
using namespace Desktop;

int main(int argc, char* argv[])
{
	SetGraphicsMode(1024, 768);
	Object* pic = Open("/Boot Disk/tulips.bmp");
	char* bitmap = new char[pic->GetSize()];
	pic->Read(bitmap, pic->GetSize());
	DrawBitmap(bitmap, pic->GetSize(), 50, 50);
}
