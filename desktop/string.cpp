/***************************************************************
* Desktop Advanced Operating System
* String
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0003
***************************************************************/

#include "string.h"

bool string::compare(char* str1, char* str2)
{
	/* Returns true if the two strings are the same. */
	for(int i = 0; ; i++)
	{
		if(str1[i] != str2[i])
			return false;
		if(!str1[i])
			return true;
	}
}

int string::combine(char* str1, char* str2, char* buf)
{
	/* Combines str1 and str2, and leaves the output in buf. */
	int i;
	for(i = 0; ; i++)
	{
		buf[i] = str1[i];
		if(!str1[i])
			goto out_of_loop;
	}
out_of_loop:
	for(int n = 0; ; n++)
	{
		buf[i+n] = str2[n];
		if(!str2[n])
			return 0;
	}
}

int string::copy(char* str1, char* str2)
{
	/* Copies str1 into str2. */
	for(int i=0; ; i++)
	{
		str2[i] = str1[i];
		if(!str1[i])
			return 0;
	}
}