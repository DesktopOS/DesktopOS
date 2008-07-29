#include <stdio.h>

struct _reent *_impure_ptr;

extern "C" size_t fwrite(const void *ptr, size_t size, size_t nitems, FILE *stream)
{
	return 0;
}

extern "C" ssize_t write(int fildes, const void *buf, size_t nbyte)
{
	return 0;
}

extern "C" int fputs(const char *s, FILE *stream)
{
	return 0;
}

extern "C" int fputc(int c, FILE *stream)
{
	return 0;
}
