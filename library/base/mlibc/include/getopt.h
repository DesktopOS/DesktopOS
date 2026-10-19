#pragma once

#include <bits/getopt.h>

#ifdef __cplusplus
extern "C" {
#endif

// GNU's long-option parsing, which mlibc has only in its glibc option, which this system does not
// build; external/meson.build compiles that option's getopt.cpp alone, since it is getopt's own
// parser in its long modes. getopt and its variables are <unistd.h>'s. As in glibc, setting optind
// to zero starts parsing again from the beginning; there is no BSD optreset.
extern char *optarg;
extern int optind;
extern int opterr;
extern int optopt;

int getopt(int __argc, char *const __argv[], const char *__optstring);
int getopt_long(int __argc, char *const __argv[], const char *__optstring,
                const struct option *__longopts, int *__longindex);
int getopt_long_only(int __argc, char *const __argv[], const char *__optstring,
                     const struct option *__longopts, int *__longindex);

#ifdef __cplusplus
}
#endif
