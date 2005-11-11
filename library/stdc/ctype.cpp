/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Character Class Tests (Standard C)
* Desktop Core Library
****************************************/

#include <ctype.h>

int isalnum(int c)
{
	return isalpha(c) | isdigit(c);
}

int isalpha(int c)
{
	return isupper(c) | islower(c);
}

int iscntrl(int c)
{
	if ((c >= 0 && c <= 0x1f) || c == 0x7f)
		return 1;
	return 0;
}

int isdigit(int c)
{
	if (c >= '0' && c <= '9')
		return 1;
	return 0;
}

int isgraph(int c)
{
	if (c >= '!' && c <= '~')
		return 1;
	return 0;
}

int islower(int c)
{
	if (c >= 'a' && c <= 'z')
		return 1;
	return 0;
}

int isprint(int c)
{
	if (c >= ' ' && c <= '~')
		return 1;
	return 0;
}

int ispunct(int c)
{
	if ((c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~'))
		return 1;
	return 0;
}

int isspace(int c)
{
	if (c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r' || c == ' ')
		return 1;
	return 0;
}

int isupper(int c)
{
	if (c >= 'A' && c <= 'Z')
		return 1;
	return 0;
}

int isxdigit(int c)
{
	if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))
		return 1;
	return 0;
}

int tolower(int c)
{
	if (c >= 'A' && c <= 'Z')
		return c + 40;
	return c;
}

int toupper(int c)
{
	if (c >= 'a' && c <= 'z')
		return c - 40;
	return c;
}
