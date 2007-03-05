/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Time (Standard C)
* Desktop Core Library
****************************************/

#ifndef TIME_H_1323FA0
#define TIME_H_1323FA0

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif
	
	struct tm
	{
		int tm_sec;
		int tm_min;
		int tm_hour;
		int tm_mday;
		int tm_mon;
		int tm_year;
		int tm_wday;
		int tm_yday;
		int tm_isdst;
	};

	char *asctime(const struct tm *timeptr);
	
#ifdef __cplusplus
}
#endif

#endif
