/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Standard Library (Standard C)
* Desktop Core Library
****************************************/

#ifndef STDLIB_H_1321834
#define STDLIB_H_1321834

#include <wchar.h>

typedef unsigned long size_t;
typedef long ssize_t;
#define NULL				0
#define EXIT_FAILURE		1
#define MB_CUR_MAX			2

#ifdef __cplusplus
extern "C" {
#endif

	typedef struct
	{
		int quot;
		int rem;
	} div_t;

	typedef struct
	{
		long quot;
		long rem;
	} ldiv_t;

	void abort();
	int abs(int n);
	int atexit(void (*fcm)(void));
	int atoi(const char* s);
	long atol(const char* s);
	void* calloc(size_t nobj, size_t size);
	div_t div(int num, int denom);
	void exit(int status);
	void free(void* p);
	char* getenv(const char* name);
	long labs(long n);
	ldiv_t ldiv(long num, long denom);
	void* malloc(size_t size);
	int mbtowc(wchar_t *pwc, const char *s, size_t n);
	void* realloc(void* p, size_t size);
	long strtol(const char* s, char** endp, int base);

#ifdef __cplusplus
}
#endif

#endif
