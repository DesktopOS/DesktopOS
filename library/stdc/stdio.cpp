/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Standard Input/Output (Standard C)
* Desktop Core Library
****************************************/

#include <desktop.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <div64.h>
using namespace Desktop;

FILE *stdout = (FILE*)1, *stderr = (FILE*)2, *stdin = (FILE*)0;

#define LEFT	1
#define PLUS	2
#define SPACE	4
#define SPECIAL	8
#define ZEROPAD	16
#define LARGE	32
#define SIGN	64
#define PAGE_SIZE	4096

static char * number(char * buf, char * end, unsigned long long num, int base, int size, int precision, int type);
static int skip_atoi(const char **s);

int fclose(FILE *stream)
{
	((Object*)(stream->object))->Close();
	return 0;
}

int ferror(FILE *stream)
{
	return 0;
}

int fflush(FILE* stream)
{
	return 0;
}

FILE* fopen(const char* filename, const char* mode)
{
	FILE* file = (FILE*)malloc(sizeof(FILE));
	if (!strcmp(mode, "w") || !strcmp(mode, "wb"))
		file->mode = FOPEN_WRITE;
	else if (!strcmp(mode, "a") || !strcmp(mode, "ab"))
		file->mode = FOPEN_APPEND;
	else if (!strcmp(mode, "r+") || !strcmp(mode, "rb+") || !strcmp(mode, "r+b"))
		file->mode = FOPEN_READWRITE;
	else if (!strcmp(mode, "w+") || !strcmp(mode, "wb+") || !strcmp(mode, "w+b"))
		file->mode = FOPEN_WRITEUPDATE;
	else if (!strcmp(mode, "a+") || !strcmp(mode, "ab+") || !strcmp(mode, "a+b"))
		file->mode = FOPEN_APPENDUPDATE;
	else
		file->mode = FOPEN_READ;
	
	Object* object = Open(filename);
	if (object)
	{
		file->object = object;
		return file;
	}
	
	if (file->mode == FOPEN_READ || file->mode == FOPEN_READWRITE)
	{
		free(file);
		return NULL;
	}
	
	object = new Object(filename);
	if (object)
	{
		file->object = object;
		return file;
	}
	
	free(file);
	return NULL;
}

int fprintf(FILE* stream, const char* format, ...)
{
	va_list args;
	int ret = 0;

	va_start(args, format);
	ret = vfprintf(stream, format, args);
	va_end(args);

	return ret;
}

int fputc(int c, FILE *stream)
{
	if (stream == (FILE*)2 || stream == (FILE*)1)
	{
		stderr = fopen("/System/Devices/Console", "w");
		stdout = fopen("/System/Devices/Console", "w");
		stream = stdout;
	}
	char buf[2];
	buf[0] = c;
	buf[1] = 0;
	if (((Object*)(stream->object))->Write(buf) == STATUS_OK)
		return 0;
	else
		return EOF;
}

int fputs(const char* s, FILE* stream)
{
	if (stream == (FILE*)2 || stream == (FILE*)1)
	{
		stderr = fopen("/System/Devices/Console", "w");
		stdout = fopen("/System/Devices/Console", "w");
		stream = stdout;
	}
	if (((Object*)(stream->object))->Write(s) == STATUS_OK)
		return 0;
	else
		return EOF;
}

size_t fwrite(const void* ptr, size_t size, size_t nobj, FILE* stream)
{
	return 0;
}

int printf(const char* format, ...)
{
	va_list args;
	int ret = 0;

	va_start(args, format);
	ret = vprintf(format, args);
	va_end(args);

	return ret;
}

int putc(int c, FILE *stream)
{
	return fputc(c, stream);
}

int putchar(int c)
{
	return fputc(c, stdout);
}

wint_t putwchar(wchar_t wc)
{
	return putchar((int)wc);
}

int puts(const char *s)
{
	return fputs(s, stdout);
}

int sprintf(char* s, const char* format, ...)
{
	va_list args;
	int ret = 0;

	va_start(args, format);
	ret = vsprintf(s, format, args);
	va_end(args);

	return ret;
}

int vfprintf(FILE* stream, const char* format, va_list arg)
{
	char* buffer = new char[1024];
	int ret = vsprintf(buffer, format, arg);
	fputs(buffer, stream);
	delete[] buffer;
	return ret;
}

int vprintf(const char* format, va_list arg)
{
	return vfprintf(stdout, format, arg);
}

static char * number(char * buf, char * end, unsigned long long num, int base, int size, int precision, int type)
{
	char c,sign,tmp[66];
	const char *digits;
	static const char small_digits[] = "0123456789abcdefghijklmnopqrstuvwxyz";
	static const char large_digits[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
	int i;

	digits = (type & LARGE) ? large_digits : small_digits;
	if (type & LEFT)
		type &= ~ZEROPAD;
	if (base < 2 || base > 36)
		return 0;
	c = (type & ZEROPAD) ? '0' : ' ';
	sign = 0;
	if (type & SIGN) {
		if ((signed long long) num < 0) {
			sign = '-';
			num = - (signed long long) num;
			size--;
		} else if (type & PLUS) {
			sign = '+';
			size--;
		} else if (type & SPACE) {
			sign = ' ';
			size--;
		}
	}
	if (type & SPECIAL) {
		if (base == 16)
			size -= 2;
		else if (base == 8)
			size--;
	}
	i = 0;
	if (num == 0)
		tmp[i++]='0';
	else while (num != 0)
		tmp[i++] = digits[do_div(num,base)];
	if (i > precision)
		precision = i;
	size -= precision;
	if (!(type&(ZEROPAD+LEFT))) {
		while(size-->0) {
			if (buf <= end)
				*buf = ' ';
			++buf;
		}
	}
	if (sign) {
		if (buf <= end)
			*buf = sign;
		++buf;
	}
	if (type & SPECIAL) {
		if (base==8) {
			if (buf <= end)
				*buf = '0';
			++buf;
		} else if (base==16) {
			if (buf <= end)
				*buf = '0';
			++buf;
			if (buf <= end)
				*buf = digits[33];
			++buf;
		}
	}
	if (!(type & LEFT)) {
		while (size-- > 0) {
			if (buf <= end)
				*buf = c;
			++buf;
		}
	}
	while (i < precision--) {
		if (buf <= end)
			*buf = '0';
		++buf;
	}
	while (i-- > 0) {
		if (buf <= end)
			*buf = tmp[i];
		++buf;
	}
	while (size-- > 0) {
		if (buf <= end)
			*buf = ' ';
		++buf;
	}
	return buf;
}

static int skip_atoi(const char **s)
{
	int i=0;

	while (isdigit(**s))
		i = i*10 + *((*s)++) - '0';
	return i;
}

int vsprintf(char *buf, const char *fmt, va_list args)
{
	size_t size = 0xFFFFFFF;

	int len;
	unsigned long long num;
	int i, base;
	char *str, *end, c;
	const char *s;

	int flags;		/* flags to number() */

	int field_width;	/* width of output field */
	int precision;		/* min. # of digits for integers; max
				   number of chars for from string */
	int qualifier;		/* 'h', 'l', or 'L' for integer fields */
				/* 'z' support added 23/7/1999 S.H.    */
				/* 'z' changed to 'Z' --davidm 1/25/99 */

	str = buf;
	end = buf + size - 1;

	if (end < buf - 1) {
		end = ((char *) -1);
		size = end - buf + 1;
	}

	for (; *fmt ; ++fmt) {
		if (*fmt != '%') {
			if (str <= end)
				*str = *fmt;
			++str;
			continue;
		}

		/* process flags */
		flags = 0;
		repeat:
			++fmt;		/* this also skips first '%' */
			switch (*fmt) {
				case '-': flags |= LEFT; goto repeat;
				case '+': flags |= PLUS; goto repeat;
				case ' ': flags |= SPACE; goto repeat;
				case '#': flags |= SPECIAL; goto repeat;
				case '0': flags |= ZEROPAD; goto repeat;
			}

		/* get field width */
		field_width = -1;
		if (isdigit(*fmt))
			field_width = skip_atoi(&fmt);
		else if (*fmt == '*') {
			++fmt;
			/* it's the next argument */
			field_width = va_arg(args, int);
			if (field_width < 0) {
				field_width = -field_width;
				flags |= LEFT;
			}
		}

		/* get the precision */
		precision = -1;
		if (*fmt == '.') {
			++fmt;	
			if (isdigit(*fmt))
				precision = skip_atoi(&fmt);
			else if (*fmt == '*') {
				++fmt;
				/* it's the next argument */
				precision = va_arg(args, int);
			}
			if (precision < 0)
				precision = 0;
		}

		/* get the conversion qualifier */
		qualifier = -1;
		if (*fmt == 'h' || *fmt == 'l' || *fmt == 'L' ||
		    *fmt =='Z' || *fmt == 'z') {
			qualifier = *fmt;
			++fmt;
			if (qualifier == 'l' && *fmt == 'l') {
				qualifier = 'L';
				++fmt;
			}
		}

		/* default base */
		base = 10;

		switch (*fmt) {
			case 'c':
				if (!(flags & LEFT)) {
					while (--field_width > 0) {
						if (str <= end)
							*str = ' ';
						++str;
					}
				}
				c = (unsigned char) va_arg(args, int);
				if (str <= end)
					*str = c;
				++str;
				while (--field_width > 0) {
					if (str <= end)
						*str = ' ';
					++str;
				}
				continue;

			case 's':
				s = va_arg(args, char *);
				if ((unsigned long)s < PAGE_SIZE)
					s = "<NULL>";

				len = strnlen(s, precision);

				if (!(flags & LEFT)) {
					while (len < field_width--) {
						if (str <= end)
							*str = ' ';
						++str;
					}
				}
				for (i = 0; i < len; ++i) {
					if (str <= end)
						*str = *s;
					++str; ++s;
				}
				while (len < field_width--) {
					if (str <= end)
						*str = ' ';
					++str;
				}
				continue;

			case 'p':
				if (field_width == -1) {
					field_width = 2*sizeof(void *);
					flags |= ZEROPAD;
				}
				str = number(str, end,
						(unsigned long) va_arg(args, void *),
						16, field_width, precision, flags);
				continue;


			case 'n':
				/* FIXME:
				* What does C99 say about the overflow case here? */
				if (qualifier == 'l') {
					long * ip = va_arg(args, long *);
					*ip = (str - buf);
				} else if (qualifier == 'Z' || qualifier == 'z') {
					size_t * ip = va_arg(args, size_t *);
					*ip = (str - buf);
				} else {
					int * ip = va_arg(args, int *);
					*ip = (str - buf);
				}
				continue;

			case '%':
				if (str <= end)
					*str = '%';
				++str;
				continue;

				/* integer number formats - set up the flags and "break" */
			case 'o':
				base = 8;
				break;

			case 'X':
				flags |= LARGE;
			case 'x':
				base = 16;
				break;

			case 'd':
			case 'i':
				flags |= SIGN;
			case 'u':
				break;

			default:
				if (str <= end)
					*str = '%';
				++str;
				if (*fmt) {
					if (str <= end)
						*str = *fmt;
					++str;
				} else {
					--fmt;
				}
				continue;
		}
		if (qualifier == 'L')
			num = va_arg(args, long long);
		else if (qualifier == 'l') {
			num = va_arg(args, unsigned long);
			if (flags & SIGN)
				num = (signed long) num;
		} else if (qualifier == 'Z' || qualifier == 'z') {
			num = va_arg(args, size_t);
		} else if (qualifier == 'h') {
			num = (unsigned short) va_arg(args, int);
			if (flags & SIGN)
				num = (signed short) num;
		} else {
			num = va_arg(args, unsigned int);
			if (flags & SIGN)
				num = (signed int) num;
		}
		str = number(str, end, num, base,
				field_width, precision, flags);
	}
	if (str <= end)
		*str = '\0';
	else if (size > 0)
		/* don't write out a null byte if the buf size is zero */
		*end = '\0';
	/* the trailing null byte doesn't count towards the total
	* ++str;
	*/
	return str-buf;
}
