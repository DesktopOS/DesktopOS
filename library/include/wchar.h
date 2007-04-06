/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Wide character support (Standard C)
* Desktop Core Library
****************************************/

#ifndef WCHAR_H_1321A85
#define WCHAR_H_1321A85

#ifndef __cplusplus
	typedef int wchar_t;
#endif
typedef long wint_t;

#ifdef __cplusplus
extern "C" {
#endif

	 wint_t putwchar(wchar_t wc);

#ifdef __cplusplus
}
#endif

#endif
