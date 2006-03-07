/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Standard Input/Output (Standard C)
* Desktop Core Library
****************************************/

#ifndef STDIO_H_132183F
#define STDIO_H_132183F

#include <desktop.h>

#define EOF					-1
#define NULL				0

extern "C"
{
	struct FILE
	{
		Desktop::Object* object;
	};

	FILE *stdin, *stdout, *stderr;

	FILE* fopen(const char* filename, const char* mode);
	int fputc(int c, FILE *stream);
	int fputs(const char *s);
	int putc(int c, FILE *stream);
	int putchar(int c);
	int puts(const char *s);
}

#endif
