/*
 *  string.cpp
 *  DesktopOS
 *
 *  Created by Andrew Harper on 11/23/07.
 *  Copyright 2007 __MyCompanyName__. All rights reserved.
 *
 */

#include <string.h>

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

size_t strnlen(const char *s, size_t maxlen)
{
	size_t i = 0;
	while (s[i] && i < maxlen)
		i++;
	return i;
}

void *memmove(void *dst_void, const void *src_void, size_t length)
{
	char *dst = (char*)dst_void;
	  const char *src = (const char*)src_void;

	  if (src < dst && dst < src + length)
	    {
	      /* Have to copy backwards */
	      src += length;
	      dst += length;
	      while (length--)
		{
		  *--dst = *--src;
		}
	    }
	  else
	    {
	      while (length--)
		{
		  *dst++ = *src++;
		}
	    }

	  return dst_void;
}
