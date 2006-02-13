/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Standard Library (Standard C)
* Desktop Core Library
****************************************/

#ifndef STDLIB_H_1321834
#define STDLIB_H_1321834

typedef unsigned size_t;
#define NULL				0

extern "C"
{
	void* malloc(size_t size);
	void free(void* p);
}

#endif
