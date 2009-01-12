/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Memory management (POSIX)
* Desktop Core Library
****************************************/

#ifndef MMAN_H_1324007
#define MMAN_H_1324007

#include <sys/types.h>

#define PROT_READ       1
#define PROT_WRITE      2
#define MAP_PRIVATE     4

#ifdef __cplusplus
extern "C" {
#endif
        
        void *mmap(void *addr, size_t len, int prot, int flags, int fildes, off_t off);
        int munmap(void *addr, size_t len);
        
#ifdef __cplusplus
}
#endif

#endif
