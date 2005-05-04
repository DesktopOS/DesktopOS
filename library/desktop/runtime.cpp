/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Runtime library
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

bool Desktop::CompareString(char* str1, char* str2)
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

void Desktop::ConcatenateString(char* str1, char* str2)
{
	int i = 0;
	while (str1[i++]);
	int n = 0;
	i--;
	while (str2[n])
		str1[i++] = str2[n++];
	str1[i] = 0;
}

void Desktop::CopyString(char* dest, char* src)
{
	int i = 0;
	while (src[i])
		dest[i] = src[i++];
	dest[i] = 0;
}
