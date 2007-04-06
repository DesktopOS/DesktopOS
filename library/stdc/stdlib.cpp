/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Standard Library (Standard C)
* Desktop Core Library
****************************************/

#include <stdlib.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <desktop.h>
using namespace Desktop;

void abort()
{
	GetCurrentProcess()->Terminate();
	while (1);
}

int abs(int n)
{
	return n & 0x7FFFFFFF;
}

int atexit(void (*fcm)(void))
{
	return -1;
}

int atoi(const char* s)
{
	return (int)strtol(s, (char**)NULL, 10);
}

long atol(const char* s)
{
	return strtol(s, (char**)NULL, 10);
}

div_t div(int num, int denom)
{
	div_t r;
	r.quot = num / denom;
	r.rem = num % denom;

	if (num >= 0 && r.rem < 0)
	{
		++r.quot;
		r.rem -= denom;
	}
	else if (num < 0 && r.rem > 0)
	{
		--r.quot;
		r.rem += denom;
	}

	return r;
}

void exit(int status)
{
	GetCurrentProcess()->Terminate();
	while (1);
}

char* getenv(const char* name)
{
	return NULL;
}

long labs(long n)
{
	return n & 0x7FFFFFFF;
}

ldiv_t ldiv(long num, long denom)
{
	ldiv_t r;
	r.quot = num / denom;
	r.rem = num % denom;

	if (num >= 0 && r.rem < 0)
	{
		++r.quot;
		r.rem -= denom;
	}
	else if (num < 0 && r.rem > 0)
	{
		--r.quot;
		r.rem += denom;
	}

	return r;
}

int mbtowc(wchar_t *pwc, const char *s, size_t n)
{
	if (!s || !pwc)
		return 0;
	*pwc = *s & 0xFF;
	/*if (*s)
		return 2;
	else*/
		return 0;
}

long strtol(const char* s, char** endptr, int base)
{
	register unsigned long acc;
	register int c;
	register unsigned long cutoff;
	register int neg = 0, any, cutlim;

	/*
	 * Skip white space and pick up leading +/- sign if any.
	 * If base is 0, allow 0x for hex and 0 for octal, else
	 * assume decimal; if base is already 16, allow 0x.
	 */
	do {
		c = *s++;
	} while (isspace(c));
	if (c == '-') {
		neg = 1;
		c = *s++;
	} else if (c == '+')
		c = *s++;
	if ((base == 0 || base == 16) &&
	    c == '0' && (*s == 'x' || *s == 'X')) {
		c = s[1];
		s += 2;
		base = 16;
	}
	if (base == 0)
		base = c == '0' ? 8 : 10;

	/*
	 * Compute the cutoff value between legal numbers and illegal
	 * numbers.  That is the largest legal value, divided by the
	 * base.  An input number that is greater than this value, if
	 * followed by a legal input character, is too big.  One that
	 * is equal to this value may be valid or not; the limit
	 * between valid and invalid numbers is then based on the last
	 * digit.  For instance, if the range for longs is
	 * [-2147483648..2147483647] and the input base is 10,
	 * cutoff will be set to 214748364 and cutlim to either
	 * 7 (neg==0) or 8 (neg==1), meaning that if we have accumulated
	 * a value > 214748364, or equal but the next digit is > 7 (or 8),
	 * the number is too big, and we will return a range error.
	 *
	 * Set any if any `digits' consumed; make it negative to indicate
	 * overflow.
	 */
	cutoff = neg ? -(unsigned long)LONG_MIN : LONG_MAX;
	cutlim = cutoff % (unsigned long)base;
	cutoff /= (unsigned long)base;
	for (acc = 0, any = 0;; c = *s++) {
		if (isdigit(c))
			c -= '0';
		else if (isalpha(c))
			c -= isupper(c) ? 'A' - 10 : 'a' - 10;
		else
			break;
		if (c >= base)
			break;
               if (any < 0 || acc > cutoff || (acc == cutoff && c > cutlim))
			any = -1;
		else {
			any = 1;
			acc *= base;
			acc += c;
		}
	}
	if (any < 0) {
		acc = neg ? LONG_MIN : LONG_MAX;
		errno = ERANGE;
	} else if (neg)
		acc = -acc;
	if (endptr != 0)
		*endptr = (char *) (any ? s - 1 : s);
	return (acc);
}
