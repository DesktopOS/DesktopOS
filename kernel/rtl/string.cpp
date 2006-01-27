/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* String functions
* Desktop Core Component
****************************************/

#include <rtl.h>
using namespace Kernel;

void Runtime::CopyString(char* dest, char* src)
{
	int i = 0;
	while (src[i])
		dest[i] = src[i++];
	dest[i] = 0;
}

bool Runtime::CompareString(char* str1, char* str2)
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

void Runtime::ConcatenateString(char* str1, char* str2)
{
	int i = 0;
	while (str1[i++]);
	int n = 0;
	i--;
	while (str2[n])
		str1[i++] = str2[n++];
	str1[i] = 0;
}

unsigned Runtime::StringLength(char* str)
{
	unsigned i = 0;
	while (str[i++] != 0);
	return i - 1;
}

void Runtime::ToUppercase(char* dest, char* src)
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
