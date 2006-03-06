/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* String Operations (Standard C)
* Desktop Core Library
****************************************/

#include <string.h>
#include <stdlib.h>

char* strcpy(char* s, const char* ct)
{
	int i = 0;
	while (ct[i])
	{
		s[i] = ct[i];
		i++;
	}
	s[i] = 0;
	return s;
}

char* strncpy(char* s, const char* ct, size_t n)
{
	unsigned i = 0;
	while (ct[i])
	{
		s[i] = ct[i];
		i++;
		if (i >= n)
			break;
	}
	for ( ; i < n; i++)
		s[i] = 0;
	return s;
}

char* strcat(char* s, const char* ct)
{
	int i = 0;
	while (s[i])
		i++;
	int t = 0;
	while (ct[t])
		s[i++] = ct[t++];
	s[i] = 0;
	return s;
}

char* strncat(char* s, const char* ct, size_t n)
{
	unsigned i = 0;
	while (s[i])
		i++;
	unsigned t = 0;
	while (ct[t])
	{
		s[i++] = ct[t++];
		if (t >= n)
			break;
	}
	s[i] = 0;
	return s;
}

char* strchr(const char* cs, int c)
{
	int i = 0;
	while (cs[i])
	{
		if (cs[i] == c)
			return (char*)(cs + i);
		i++;
	}
	return NULL;
}

char* strrchr(const char* cs, int c)
{
	int i = 0;
	int k = -1;
	while (cs[i])
	{
		if (cs[i] == c)
			k = i;
		i++;
	}
	if (k > -1)
		return (char*)(cs + k);
	return NULL;
}

size_t strlen(const char* cs)
{
	int i = 0;
	while (cs[i])
		i++;
	return i;
}

void* memcpy(void* s, const void* ct, size_t n)
{
	char* dest = (char*)s;
	char* source = (char*)ct;
	for (unsigned i=0; i<n; i++)
		dest[i] = source[i];
	return s;
}

void* memmove(void* s, const void* ct, size_t n)
{
	char* dest = (char*)s;
	char* source = (char*)ct;
	char* u = (char*)malloc(n);
	for (unsigned i=0; i<n; i++)
		u[i] = source[i];
	for (unsigned i=0; i<n; i++)
		dest[i] = u[i];
	free(u);
	return s;
}
