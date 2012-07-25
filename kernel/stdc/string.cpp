#include <string.h>

#define UNALIGNED(X, Y) \
  (((long)X & (sizeof (long) - 1)) | ((long)Y & (sizeof (long) - 1)))
#define DETECTNULL(X) (((X) - 0x01010101) & ~(X) & 0x80808080)
#define TOO_SMALL(LEN) ((LEN) < sizeof (long))

size_t strlen(const char* s)
{
    size_t i=0;
    while (s[i]) {
        i++;
    }

    return i;
}

char* strcat(char *s1, const char *s2)
{
    char *s = s1;

    while (*s1)
        s1++;

    while ((*s1++ = *s2++));
    return s;
}

char* strcpy(char* dst0, const char* src0)
{
    char *s = dst0;
    while ((*dst0++ = *src0++));
    return s;
}

char* strncpy(char* dst0, const char* src0, size_t count)
{
  char *dst = dst0;
  _CONST char *src = src0;
  long *aligned_dst;
  _CONST long *aligned_src;

  /* If SRC and DEST is aligned and count large enough, then copy words.  */
  if (!UNALIGNED (src, dst) && !TOO_SMALL (count))
    {
      aligned_dst = (long*)dst;
      aligned_src = (long*)src;

      /* SRC and DEST are both "long int" aligned, try to do "long int"
     sized copies.  */
      while (count >= sizeof (long int) && !DETECTNULL(*aligned_src))
    {
      count -= sizeof (long int);
      *aligned_dst++ = *aligned_src++;
    }

      dst = (char*)aligned_dst;
      src = (char*)aligned_src;
    }

  while (count > 0)
    {
      --count;
      if ((*dst++ = *src++) == '\0')
    break;
    }

  while (count-- > 0)
    *dst++ = '\0';

  return dst0;
}

size_t strnlen(const char *s, size_t maxlen)
{
    size_t i = 0;
    while (s[i] && i < maxlen)
        i++;
    return i;
}

void *memmove(void *dst_void, const void *src_void, size_t length)
{
    char *dst = (char*)dst_void;
      const char *src = (const char*)src_void;

      if (src < dst && dst < src + length)
        {
          /* Have to copy backwards */
          src += length;
          dst += length;
          while (length--)
        {
          *--dst = *--src;
        }
        }
      else
        {
          while (length--)
        {
          *dst++ = *src++;
        }
        }

      return dst_void;
}