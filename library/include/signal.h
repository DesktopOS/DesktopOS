/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Signal handler (Standard C)
* Desktop Core Library
****************************************/

#ifndef SIGNAL_H_1321A84
#define SIGNAL_H_1321A84

#define SIG_ERR		0
#define SIGALRM		1

#ifdef	__cplusplus
extern "C" {
#endif

	void (*signal(int sig, void (*func)(int)))(int);

#ifdef	__cplusplus
}
#endif

#endif
