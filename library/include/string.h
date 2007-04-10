/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* String Operations (Standard C)
* Desktop Core Library
****************************************/

#ifndef STRING_H_1321834
#define STRING_H_1321834

#include <stdlib.h>

#define NULL				0

#ifdef __cplusplus
extern "C" {
#endif

	int memcmp(const void *s1, const void *s2, size_t n);
	void* memcpy(void* s, const void* ct, size_t n);
	void* memmove(void* s, const void* ct, size_t n);
	void* memset(void* s, int c, size_t n);
	char* strcat(char* s, const char* ct);
	char* strchr(const char* cs, int c);
	int strcmp(const char* cs, const char* ct);
	char* strcpy(char* s, const char* ct);
	size_t strcspn(const char* cs, const char* ct);
	char* strerror(int n);
	size_t strlen(const char* cs);
	char* strncat(char* s, const char* ct, size_t n);
	int strncmp(const char* cs, const char* ct, size_t n);
	char* strncpy(char* s, const char* ct, size_t n);
	size_t strnlen(const char *s, size_t maxlen);
	char* strpbrk(const char* cs, const char* ct);
	char* strrchr(const char* cs, int c);
	size_t strspn(const char* cs, const char* ct);
	char* strstr(const char* cs, const char* ct);
	char* strtok(char* s, const char* t);

#ifdef __cplusplus
}
#endif

#endif
