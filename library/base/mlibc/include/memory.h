// The historical header for the memory functions, which <string.h> declares. glibc and musl still
// provide it, mlibc only in its glibc option, which this system does not build, and some programs
// still include it, such as SQLite's base85 extension in its shell.
#pragma once

#include <string.h>
