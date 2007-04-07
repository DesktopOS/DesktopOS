/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Standard C Runtime
* Desktop Core Component
****************************************/

#ifndef STDC_H_1324007
#define STDC_H_1324007

#define PROT_READ	1
#define PROT_WRITE	2
#define MAP_PRIVATE	4

typedef unsigned long size_t;
typedef unsigned off_t;

extern "C"
{
	void free(void *ptr);
	void *malloc(size_t size);
	void *memalign(size_t blocksize, size_t bytes);
	void *memcpy(void *s1, const void *s2, size_t n);
	void *memset(void *s, int c, size_t n);
	void *mmap(void *addr, size_t len, int prot, int flags, int fildes, off_t off);
	int munmap(void *addr, size_t len);
}

#endif
