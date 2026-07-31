/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Runtime library
 * Desktop Core Library
 ****************************************/

#include <desktop.h>
using namespace Desktop;

void *memcpy(void *s1, const void *s2, size_t n) {
  unsigned char *d = (unsigned char *)s1;
  unsigned char *s = (unsigned char *)s2;
  for (unsigned i = 0; i < n; i++)
    d[i] = s[i];
  return s1;
}

void *memset(void *s, int c, size_t n) {
  unsigned char *b = (unsigned char *)s;
  for (unsigned i = 0; i < n; i++)
    b[i] = (unsigned char)c;
  return s;
}

size_t strlen(const char *str) {
  unsigned i = 0;
  while (str[i++] != 0)
    ;
  return i - 1;
}

bool Desktop::ConcatenateString(char *dest, const char *src, unsigned size) {
  if (!size)
    return false;

  unsigned i = 0, n = 0;
  while (dest[i++])
    ;
  i--;

  do {
    if (size <= i + 1) {
      dest[i] = 0;
      if (src[n])
        return false;
      else
        return true;
    }
    dest[i++] = src[n];
  } while (src[n++]);

  return true;
}

bool Desktop::CopyString(char *dest, const char *src, unsigned size) {
  if (!size)
    return false;

  unsigned i = 0;
  do {
    if (size <= i + 1) {
      dest[i] = 0;
      if (src[i])
        return false;
      else
        return true;
    }
    dest[i] = src[i];
  } while (src[i++]);

  return true;
}

unsigned Desktop::EndianFlip(const void *number) {
  unsigned char *numPtr = (unsigned char *)number;
  unsigned h2 = (unsigned char)*(numPtr + 3);
  unsigned h = (unsigned char)*(numPtr + 2);
  unsigned l2 = (unsigned char)*(numPtr + 1);
  unsigned l = (unsigned char)*(numPtr);
  unsigned newnum = (h2 << 24) + (h << 16) + (l2 << 8) + l;
  return newnum;
}

unsigned Desktop::EndianFlip24(const void *number) {
  unsigned char *numPtr = (unsigned char *)number;
  unsigned h2 = (unsigned char)*(numPtr + 2);
  unsigned h = (unsigned char)*(numPtr + 1);
  unsigned l = (unsigned char)*(numPtr);
  unsigned newnum = (h2 << 16) + (h << 8) + l;
  return newnum & 0xffffff;
}

unsigned short Desktop::EndianFlip16(const void *number) {
  unsigned char *numPtr = (unsigned char *)number;
  unsigned h = (unsigned char)*(numPtr + 1);
  unsigned l = (unsigned char)*(numPtr);
  unsigned newnum = (h << 8) + l;
  return newnum;
}

void Desktop::PadString(const char *src, char *dest, unsigned padding) {
  unsigned i;
  bool zero = false;

  for (i = 0; i < padding; i++) {
    if (src[i] == 0 || zero) {
      dest[i] = ' ';
      zero = true;
    } else
      dest[i] = src[i];
  }
  dest[i] = 0;
}

unsigned Desktop::StringLength(char *str) {
  unsigned i = 0;
  while (str[i++] != 0)
    ;
  return i - 1;
}

char *Desktop::SubString(const char *str, char c) {
  int i = 0;
  while (str[i]) {
    if (str[i] == c)
      return (char *)(str + i);
    i++;
  }
  return 0;
}

int Desktop::ToInteger(char *string) {
  int value = 0;
  int i = 0;
  char c;
  while ((c = string[i++])) {
    int digit = c - '0';
    if (digit < 0 || digit > 9)
      return 0;
    value *= 10;
    value += digit;
  }
  return value;
}

void Desktop::ToString(unsigned int val, char *buffer, int radix, int padding, bool prefix) {
  char *p;         /* pointer to traverse string */
  char *firstdig;  /* pointer to first digit */
  char temp;       /* temp char */
  unsigned digval; /* value of digit */
  int digits = 0;

  p = buffer;
  firstdig = p; /* save pointer to first digit */

  if (prefix && radix == 2)
    *p++ = 'b';

  do {
    digval = (unsigned)(val % radix);
    val /= radix; /* get next digit */

    /* convert to ascii and store */
    if (digval > 9)
      *p++ = (char)(digval - 10 + 'a'); /* a letter */
    else
      *p++ = (char)(digval + '0'); /* a digit */
    digits++;
  } while (val > 0);

  if (padding && padding > digits) {
    for (int i = digits; i < padding; i++)
      *p++ = '0';
  }

  if (prefix && radix == 16) {
    *p++ = 'x';
    *p++ = '0';
  }
  if (prefix && radix == 8)
    *p++ = '0';

  /* We now have the digit of the number in the buffer, but in reverse
          order.  Thus we reverse them now. */

  *p-- = '\0'; /* terminate string; p points to last digit */

  do {
    temp = *p;
    *p = *firstdig;
    *firstdig = temp; /* swap *p and *firstdig */
    --p;
    ++firstdig; /* advance to next two digits */
  } while (firstdig < p); /* repeat until halfway */
}
