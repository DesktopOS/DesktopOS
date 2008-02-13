/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Test program
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <stdio.h>
#include <graphics.h>
#include <string.h>
using namespace Desktop;

void func(fileoffset test);

int main(int argc, char* argv[])
{
	Object* file = Open("/Boot Disk/Files/changed.txt", OVERWRITE);
	Object* input = Open("/Boot Disk/Files/RELEASE-NOTES.txt");
	char* buf = new char[input->GetSize()];
	input->Read(buf, input->GetSize(), 0);
	printf("New size: %d", input->GetSize());
	file->Write(buf, input->GetSize(), 0);
}
