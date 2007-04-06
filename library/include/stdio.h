/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Standard Input/Output (Standard C)
* Desktop Core Library
****************************************/

#ifndef STDIO_H_132183F
#define STDIO_H_132183F

#include <stdarg.h>
#include <stdlib.h>

#define EOF					-1
#define NULL				0
#define FOPEN_READ			1
#define FOPEN_WRITE			2
#define FOPEN_APPEND		3
#define FOPEN_READWRITE		4
#define FOPEN_WRITEUPDATE	5
#define FOPEN_APPENDUPDATE	6

#ifdef __cplusplus
extern "C" {
#endif

	typedef struct
	{
		void* object;
		int mode;
	} FILE;

	#ifdef __cplusplus
		extern "C" FILE *stdin, *stdout, *stderr;
	#else
		extern FILE *stdin, *stdout, *stderr;
	#endif

	int fclose(FILE *stream);
	int ferror(FILE *stream);
	int fflush(FILE* stream);
	FILE* fopen(const char* filename, const char* mode);
	int fprintf(FILE* stream, const char* format, ...);
	int fputc(int c, FILE *stream);
	int fputs(const char *s, FILE *stream);
	size_t fwrite(const void* ptr, size_t size, size_t nobj, FILE* stream);
	int printf(const char* format, ...);
	int putc(int c, FILE *stream);
	int putchar(int c);
	int puts(const char *s);
	int sprintf(char* s, const char* format, ...);
	int vfprintf(FILE* stream, const char* format, va_list arg);
	int vprintf(const char* format, va_list arg);
	int vsprintf(char* s, const char* format, va_list arg);

#ifdef __cplusplus
}
#endif

#endif
