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
#include <ctype.h>
using namespace Desktop;

void func(fileoffset test);

int main(int argc, char* argv[])
{
	puts("Hello world!\n");
	puts("Hello world!\n");
	puts("Hello world!\n");
	puts("Hello world!\n");
	
	char str[256];
	srand(42);
	ToString(rand(), str);
	puts(str);
	ToString(rand(), str);
	puts(str);
	puts("OK\n");
	
	sprintf(str, "Hello world! %d\n", 24);
	puts(str);
	
}
