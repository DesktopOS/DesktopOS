/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* String functions
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

void *memcpy(void *s1, const void *s2, size_t n)
{
	unsigned char* d = (unsigned char*)s1;
	unsigned char* s = (unsigned char*)s2;
	for (unsigned i=0; i<n; i++)
		d[i] = s[i];
	return s1;
}

void *memset(void *s, int c, size_t n)
{
	unsigned char* b = (unsigned char*)s;
	for (unsigned i=0; i<n; i++)
		b[i] = (unsigned char)c;
	return s;
}

bool Kernel::RtlConcatenateString(char* dest, const char* src, unsigned size)
{
	if (!size)
		return false;

	unsigned i = 0, n = 0;
	while (dest[i++]);
	i--;

	do
	{
		if (size <= i + 1)
		{
			dest[i] = 0;
			if (src[n])
				return false;
			else
				return true;
		}
		dest[i++] = src[n];
	} while (src[n++]);

	return true;
}

bool Kernel::RtlCopyString(char* dest, const char* src, unsigned size)
{
	if (!size)
		return false;

	unsigned i = 0;
	do
	{
		if (size <= i + 1)
		{
			dest[i] = 0;
			if (src[i])
				return false;
			else
				return true;
		}
		dest[i] = src[i];
	} while (src[i++]);

	return true;
}

char* Kernel::RtlToLowercase(char* dest, const char* src)
{
	int i = 0;
	while (src[i])
	{
		if (src[i] >= 'A' && src[i] <= 'Z')
			dest[i] = src[i] + 32;
		else
			dest[i] = src[i];
		i++;
	}
	dest[i] = 0;
	return dest;
}

bool Runtime::CompareString(const char* str1, const char* str2)
{
	int i = 0;
	while (str1[i])
	{
		if (str1[i] != str2[i++])
			return false;
	}
	if (str2[i] != 0)
		return false;
	return true;
}

int Kernel::RtlStringLength(const char* str)
{
	unsigned i = 0;
	while (str[i++] != 0);
	return i - 1;
}

void Runtime::ToUppercase(char* dest, const char* src)
{
	int i = 0;
	while (src[i])
	{
		if (src[i] >= 'a' && src[i] <= 'z')
			dest[i] = src[i] - 32;
		else
			dest[i] = src[i];
		i++;
	}
	dest[i] = 0;
}
