/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Signal handler (Standard C)
* Desktop Core Library
****************************************/

#include <signal.h>
#include <errno.h>

void (*signal(int sig, void (*func)(int)))(int)
{
	errno = ENOSYS;
	return SIG_ERR;
}
