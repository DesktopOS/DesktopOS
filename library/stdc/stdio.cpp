/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Standard Input/Output (Standard C)
* Desktop Core Library
****************************************/

#include <desktop.h>
#include <stdio.h>
#include <stdlib.h>
using namespace Desktop;

FILE *stdin, *stdout, *stderr;

FILE* fopen(const char* filename, const char* mode)
{
	Debug(filename, 0x12345678);
	Object* object = Open(filename);
	Debug(filename, object->handle);
	if (object)
	{
		FILE* file = (FILE*)malloc(sizeof(FILE));
		file->object = object;
		return file;
	}
	return NULL;
}

int fputc(int c, FILE *stream)
{
	char buf[2];
	buf[0] = c;
	buf[1] = 0;
	if (stream->object->Write(buf) == OK)
		return 0;
	else
		return EOF;
}

int fputs(const char* s, FILE* stream)
{
	if (stream->object->Write(s) == OK)
		return 0;
	else
		return EOF;
}

int putc(int c, FILE *stream)
{
	return fputc(c, stream);
}

int putchar(int c)
{
	if (!stdout)
		stdout = fopen("/System/Devices/Console", "w");
	return fputc(c, stdout);
}

int puts(const char *s)
{
	Debug(s);
	return 0;
	//if (!stdout)
		stdout = fopen("/System/Devices/Console", "w");
	return fputs(s, stdout);
}
