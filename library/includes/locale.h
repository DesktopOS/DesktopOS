/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Locale-specific Information (Standard C)
* Desktop Core Library
****************************************/

#ifndef LOCALE_H_132190D
#define LOCALE_H_132190D

#define LC_ALL			1
#define NULL			0

extern "C"
{
	char* setlocale(int category, const char* locale);
}

#endif
