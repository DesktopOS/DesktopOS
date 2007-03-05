/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* POSIX Standard Library (Standard C)
* Desktop Core Library
****************************************/

#ifndef UNISTD_H_132190D
#define UNISTD_H_132190D

#include <stdlib.h>

#ifdef	__cplusplus
extern "C" {
#endif

	extern char *optarg;
	extern int optind;
	extern int opterr;
	extern int optopt;

	struct option
	{
		const char *name;
		int has_arg;
		int *flag;
		int val;
	};

	void _exit(int);
	char *getcwd(char *buf, size_t size);
	int getopt(int argc, char *const *argv, const char *optstring);
	unsigned sleep(unsigned seconds);
	int getopt_long(int argc, char *const *argv, const char *options, const struct option *long_options, int *opt_index);
	ssize_t write(int fildes, const void *buf, size_t nbyte);

#ifdef __cplusplus
}
#endif

#endif
