/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* String Operations (Standard C)
* Desktop Core Library
****************************************/

#include <string.h>
#include <stdlib.h>

#define	op_t	unsigned long int
#define OPSIZ	(sizeof(op_t))
#define	reg_char	char
typedef unsigned char byte;
typedef unsigned chartype;
static char *olds;
#define __ptr_t	char *
__ptr_t __rawmemchr(const __ptr_t s, int c_in);


void* memset(void* dstpp, int c, size_t len)
{
	long int dstp = (long int) dstpp;

  if (len >= 8)
    {
      size_t xlen;
      op_t cccc;

      cccc = (unsigned char) c;
      cccc |= cccc << 8;
      cccc |= cccc << 16;
      if (OPSIZ > 4)
	/* Do the shift in two steps to avoid warning if long has 32 bits.  */
	cccc |= (cccc << 16) << 16;

      /* There are at least some bytes to set.
	 No need to test for LEN == 0 in this alignment loop.  */
      while (dstp % OPSIZ != 0)
	{
	  ((byte *) dstp)[0] = c;
	  dstp += 1;
	  len -= 1;
	}

      /* Write 8 `op_t' per iteration until less than 8 `op_t' remain.  */
      xlen = len / (OPSIZ * 8);
      while (xlen > 0)
	{
	  ((op_t *) dstp)[0] = cccc;
	  ((op_t *) dstp)[1] = cccc;
	  ((op_t *) dstp)[2] = cccc;
	  ((op_t *) dstp)[3] = cccc;
	  ((op_t *) dstp)[4] = cccc;
	  ((op_t *) dstp)[5] = cccc;
	  ((op_t *) dstp)[6] = cccc;
	  ((op_t *) dstp)[7] = cccc;
	  dstp += 8 * OPSIZ;
	  xlen -= 1;
	}
      len %= OPSIZ * 8;

      /* Write 1 `op_t' per iteration until less than OPSIZ bytes remain.  */
      xlen = len / OPSIZ;
      while (xlen > 0)
	{
	  ((op_t *) dstp)[0] = cccc;
	  dstp += OPSIZ;
	  xlen -= 1;
	}
      len %= OPSIZ;
    }

  /* Write the last few bytes.  */
  while (len > 0)
    {
      ((byte *) dstp)[0] = c;
      dstp += 1;
      len -= 1;
    }

  return dstpp;
}

char* strcpy(char* s, const char* ct)
{
	int i = 0;
	while (ct[i])
	{
		s[i] = ct[i];
		i++;
	}
	s[i] = 0;
	return s;
}

int strncmp(const char* s1, const char* s2, size_t n)
{
	unsigned reg_char c1 = '\0';
	unsigned reg_char c2 = '\0';

	if (n >= 4)
	{
		size_t n4 = n >> 2;
		do
		{
			c1 = (unsigned char) *s1++;
			c2 = (unsigned char) *s2++;
			if (c1 == '\0' || c1 != c2)
			return c1 - c2;
			c1 = (unsigned char) *s1++;
			c2 = (unsigned char) *s2++;
			if (c1 == '\0' || c1 != c2)
			return c1 - c2;
			c1 = (unsigned char) *s1++;
			c2 = (unsigned char) *s2++;
			if (c1 == '\0' || c1 != c2)
			return c1 - c2;
			c1 = (unsigned char) *s1++;
			c2 = (unsigned char) *s2++;
			if (c1 == '\0' || c1 != c2)
			return c1 - c2;
		} while (--n4 > 0);
		n &= 3;
	}

	while (n > 0)
	{
		c1 = (unsigned char) *s1++;
		c2 = (unsigned char) *s2++;
		if (c1 == '\0' || c1 != c2)
			return c1 - c2;
		n--;
	}

	return c1 - c2;
}

char* strncpy(char* s, const char* ct, size_t n)
{
	unsigned i = 0;
	while (ct[i])
	{
		s[i] = ct[i];
		i++;
		if (i >= n)
			break;
	}
	for ( ; i < n; i++)
		s[i] = 0;
	return s;
}

size_t strnlen(const char *s, size_t maxlen)
{
	size_t i = 0;
	while (s[i] && i < maxlen)
		i++;
	return i;
}

char* strcat(char* s, const char* ct)
{
	int i = 0;
	while (s[i])
		i++;
	int t = 0;
	while (ct[t])
		s[i++] = ct[t++];
	s[i] = 0;
	return s;
}

int strcmp(const char* p1, const char* p2)
{
	register const unsigned char *s1 = (const unsigned char *) p1;
	register const unsigned char *s2 = (const unsigned char *) p2;
	unsigned reg_char c1, c2;

	do
	{
		c1 = (unsigned char) *s1++;
		c2 = (unsigned char) *s2++;
		if (c1 == '\0')
			return c1 - c2;
	}
	while (c1 == c2);
	return c1 - c2;
}

size_t strcspn(const char* s, const char* reject)
{
	size_t count = 0;

	while (*s != '\0')
		if (strchr (reject, *s++) == NULL)
			++count;
		else
			return count;

	return count;
}

char* strncat(char* s, const char* ct, size_t n)
{
	unsigned i = 0;
	while (s[i])
		i++;
	unsigned t = 0;
	while (ct[t])
	{
		s[i++] = ct[t++];
		if (t >= n)
			break;
	}
	s[i] = 0;
	return s;
}

char* strchr(const char* cs, int c)
{
	int i = 0;
	while (cs[i])
	{
		if (cs[i] == c)
			return (char*)(cs + i);
		i++;
	}
	return NULL;
}

char* strpbrk(const char* s, const char* accept)
{
	while (*s != '\0')
	{
		const char *a = accept;
		while (*a != '\0')
			if (*a++ == *s)
				return (char *) s;
		++s;
	}

	return NULL;
}

char* strrchr(const char* cs, int c)
{
	int i = 0;
	int k = -1;
	while (cs[i])
	{
		if (cs[i] == c)
			k = i;
		i++;
	}
	if (k > -1)
		return (char*)(cs + k);
	return NULL;
}

char* strstr(const char* phaystack, const char* pneedle)
{
	const unsigned char *haystack, *needle;
	chartype b;
	const unsigned char *rneedle;

	haystack = (const unsigned char *) phaystack;

	if ((b = *(needle = (const unsigned char *) pneedle)))
	{
	  chartype c;
	  haystack--;		/* possible ANSI violation */

	  {
	chartype a;
	do
	  if (!(a = *++haystack))
		goto ret0;
	while (a != b);
	  }

	  if (!(c = *++needle))
	goto foundneedle;
	  ++needle;
	  goto jin;

	  for (;;)
	{
	  {
		chartype a;
		if (0)
		jin:{
		if ((a = *++haystack) == c)
		  goto crest;
		  }
		else
		  a = *++haystack;
		do
		  {
		for (; a != b; a = *++haystack)
		  {
			if (!a)
			  goto ret0;
			if ((a = *++haystack) == b)
			  break;
			if (!a)
			  goto ret0;
		  }
		  }
		while ((a = *++haystack) != c);
	  }
	crest:
	  {
		chartype a;
		{
		  const unsigned char *rhaystack;
		  if (*(rhaystack = haystack-- + 1) == (a = *(rneedle = needle)))
		do
		  {
			if (!a)
			  goto foundneedle;
			if (*++rhaystack != (a = *++needle))
			  break;
			if (!a)
			  goto foundneedle;
		  }
		while (*++rhaystack == (a = *++needle));
		  needle = rneedle;	/* took the register-poor aproach */
		}
		if (!a)
		  break;
	  }
	}
	}
	foundneedle:
	return (char *) haystack;
	ret0:
	return 0;
}

size_t strlen(const char* cs)
{
	int i = 0;
	while (cs[i])
		i++;
	return i;
}

size_t strspn(const char* s, const char* accept)
{
	const char *p;
	const char *a;
	size_t count = 0;

	for (p = s; *p != '\0'; ++p)
	{
		for (a = accept; *a != '\0'; ++a)
			if (*p == *a)
				break;
		if (*a == '\0')
			return count;
		else
			++count;
	}

	return count;
}

void* memcpy(void* s, const void* ct, size_t n)
{
	char* dest = (char*)s;
	char* source = (char*)ct;
	for (unsigned i=0; i<n; i++)
		dest[i] = source[i];
	return s;
}

void* memmove(void* s, const void* ct, size_t n)
{
	char* dest = (char*)s;
	char* source = (char*)ct;
	char* u = (char*)malloc(n);
	for (unsigned i=0; i<n; i++)
		u[i] = source[i];
	for (unsigned i=0; i<n; i++)
		dest[i] = u[i];
	free(u);
	return s;
}

char generic_error[] = "Generic Standard C error message";

char* strerror(int n)
{
	return generic_error;
}

char* strtok(char* s, const char* delim)
{
	char *token;

  if (s == NULL)
    s = olds;

  /* Scan leading delimiters.  */
  s += strspn (s, delim);
  if (*s == '\0')
    {
      olds = s;
      return NULL;
    }

  /* Find the end of the token.  */
  token = s;
  s = strpbrk (token, delim);
  if (s == NULL)
    /* This token finishes the string.  */
    olds = __rawmemchr (token, '\0');
  else
    {
      /* Terminate the token and make OLDS point past it.  */
      *s = '\0';
      olds = s + 1;
    }
  return token;
}


__ptr_t __rawmemchr(const __ptr_t s, int c_in)
{
  const unsigned char *char_ptr;
  const unsigned long int *longword_ptr;
  unsigned long int longword, magic_bits, charmask;
  unsigned reg_char c;

  c = (unsigned char) c_in;

  /* Handle the first few characters by reading one character at a time.
     Do this until CHAR_PTR is aligned on a longword boundary.  */
  for (char_ptr = (const unsigned char *) s;
       ((unsigned long int) char_ptr & (sizeof (longword) - 1)) != 0;
       ++char_ptr)
    if (*char_ptr == c)
      return (__ptr_t) char_ptr;

  /* All these elucidatory comments refer to 4-byte longwords,
     but the theory applies equally well to 8-byte longwords.  */

  longword_ptr = (unsigned long int *) char_ptr;

  /* Bits 31, 24, 16, and 8 of this number are zero.  Call these bits
     the "holes."  Note that there is a hole just to the left of
     each byte, with an extra at the end:

     bits:  01111110 11111110 11111110 11111111
     bytes: AAAAAAAA BBBBBBBB CCCCCCCC DDDDDDDD

     The 1-bits make sure that carries propagate to the next 0-bit.
     The 0-bits provide holes for carries to fall into.  */

  if (sizeof (longword) != 4 && sizeof (longword) != 8)
    abort ();

#if LONG_MAX <= LONG_MAX_32_BITS
  magic_bits = 0x7efefeff;
#else
  magic_bits = ((unsigned long int) 0x7efefefe << 32) | 0xfefefeff;
#endif

  /* Set up a longword, each of whose bytes is C.  */
  charmask = c | (c << 8);
  charmask |= charmask << 16;
#if LONG_MAX > LONG_MAX_32_BITS
  charmask |= charmask << 32;
#endif

  /* Instead of the traditional loop which tests each character,
     we will test a longword at a time.  The tricky part is testing
     if *any of the four* bytes in the longword in question are zero.  */
  while (1)
    {
      /* We tentatively exit the loop if adding MAGIC_BITS to
	 LONGWORD fails to change any of the hole bits of LONGWORD.

	 1) Is this safe?  Will it catch all the zero bytes?
	 Suppose there is a byte with all zeros.  Any carry bits
	 propagating from its left will fall into the hole at its
	 least significant bit and stop.  Since there will be no
	 carry from its most significant bit, the LSB of the
	 byte to the left will be unchanged, and the zero will be
	 detected.

	 2) Is this worthwhile?  Will it ignore everything except
	 zero bytes?  Suppose every byte of LONGWORD has a bit set
	 somewhere.  There will be a carry into bit 8.  If bit 8
	 is set, this will carry into bit 16.  If bit 8 is clear,
	 one of bits 9-15 must be set, so there will be a carry
	 into bit 16.  Similarly, there will be a carry into bit
	 24.  If one of bits 24-30 is set, there will be a carry
	 into bit 31, so all of the hole bits will be changed.

	 The one misfire occurs when bits 24-30 are clear and bit
	 31 is set; in this case, the hole at bit 31 is not
	 changed.  If we had access to the processor carry flag,
	 we could close this loophole by putting the fourth hole
	 at bit 32!

	 So it ignores everything except 128's, when they're aligned
	 properly.

	 3) But wait!  Aren't we looking for C, not zero?
	 Good point.  So what we do is XOR LONGWORD with a longword,
	 each of whose bytes is C.  This turns each byte that is C
	 into a zero.  */

      longword = *longword_ptr++ ^ charmask;

      /* Add MAGIC_BITS to LONGWORD.  */
      if ((((longword + magic_bits)

	    /* Set those bits that were unchanged by the addition.  */
	    ^ ~longword)

	   /* Look at only the hole bits.  If any of the hole bits
	      are unchanged, most likely one of the bytes was a
	      zero.  */
	   & ~magic_bits) != 0)
	{
	  /* Which of the bytes was C?  If none of them were, it was
	     a misfire; continue the search.  */

	  const unsigned char *cp = (const unsigned char *) (longword_ptr - 1);

	  if (cp[0] == c)
	    return (__ptr_t) cp;
	  if (cp[1] == c)
	    return (__ptr_t) &cp[1];
	  if (cp[2] == c)
	    return (__ptr_t) &cp[2];
	  if (cp[3] == c)
	    return (__ptr_t) &cp[3];
#if LONG_MAX > 2147483647
	  if (cp[4] == c)
	    return (__ptr_t) &cp[4];
	  if (cp[5] == c)
	    return (__ptr_t) &cp[5];
	  if (cp[6] == c)
	    return (__ptr_t) &cp[6];
	  if (cp[7] == c)
	    return (__ptr_t) &cp[7];
#endif
	}
    }
}
