/*
 *  string.cpp
 *  DesktopOS
 *
 *  Created by Andrew Harper on 11/23/07.
 *  Copyright 2007 __MyCompanyName__. All rights reserved.
 *
 */

#include "string.h"

size_t strlen(const char* s)
{
	size_t i=0;
	while (s[i]) {
		i++;
	}
	
	return i;
}

char* strcat(char *s1, const char *s2)
{
	char *s = s1;

	while (*s1)
		s1++;

	while ((*s1++ = *s2++));
	return s;
}

char* strcpy(char* dst0, const char* src0)
{
	char *s = dst0;
	while ((*dst0++ = *src0++));
	return s;
}
