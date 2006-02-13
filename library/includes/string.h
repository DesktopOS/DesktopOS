/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* String Operations (Standard C)
* Desktop Core Library
****************************************/

#ifndef STRING_H_1321834
#define STRING_H_1321834

typedef unsigned size_t;
#define NULL				0

extern "C"
{
	char* strcpy(char* s, const char* ct);
	char* strncpy(char* s, const char* ct, size_t n);
	char* strcat(char* s, const char* ct);
	char* strncat(char* s, const char* ct, size_t n);
	char* strchr(const char* cs, int c);
	char* strrchr(const char* cs, int c);
	size_t strlen(const char* cs);
	void* memcpy(void* s, const void* ct, size_t n);
	void* memmove(void* s, const void* ct, size_t n);
}

#endif
