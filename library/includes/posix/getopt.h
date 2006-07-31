/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Standard Library (Standard C)
* Desktop Core Library
****************************************/

#ifndef UNISTD_H_132190D
#define UNISTD_H_132190D

#define no_argument		0

#define NULL				0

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

	int getopt(int argc, char *const *argv, const char *optstring);
	int getopt_long(int argc, char *const *argv, const char *options, const struct option *long_options, int *opt_index);

#ifdef __cplusplus
}
#endif

#endif
