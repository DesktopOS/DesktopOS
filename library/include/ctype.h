/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Character Class Tests (Standard C)
* Desktop Core Library
****************************************/

#ifndef CTYPE_H_131F454
#define CTYPE_H_131F454

#ifdef __cplusplus
extern "C" {
#endif

	int isalnum(int c);
	int isalpha(int c);
	int iscntrl(int c);
	int isdigit(int c);
	int isgraph(int c);
	int islower(int c);
	int isprint(int c);
	int ispunct(int c);
	int isspace(int c);
	int isupper(int c);
	int isxdigit(int c);
	int tolower(int c);
	int toupper(int c);

#ifdef __cplusplus
}
#endif

#endif
