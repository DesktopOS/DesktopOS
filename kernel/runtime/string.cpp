/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   String routines
*   Desktop Kernel Core Component
**********************************************************/
#include <runtime.h>
#include <string.h>
using namespace Kernel;


///
/// \brief Concatenate a source string to a destination string.
///
/// This function is guaranteed to null-terminate the destination string.
///
/// \param dest : Destination string.
/// \param size : Size, in bytes, of destination string buffer.
/// \param src  : Source string to concatenate.
///
/// \return true if the entire source string was concatenated.
///
bool Kernel::ConcatenateString(char* dest, size_t size, const char* src)
{
    if (!size)
    {
        return false;
    }

    size_t i = 0, n = 0;
    while (dest[i++]);
    i--;

    do
    {
        if (size <= i + 1)
        {
            dest[i] = 0;
            if (src[n])
            {
                return false;
            }
            else
            {
                return true;
            }
        }

        dest[i++] = src[n];
    } while (src[n++]);

    return true;
}

///
/// \brief Copy source string into destination buffer.
///
/// This function is guaranteed to null-terminate the destination string.
///
/// \param dest : Destination buffer.
/// \param size : Size, in bytes, of destination buffer.
/// \param src  : Source string to copy.
///
/// \return true if the entire source string was copied.
///
bool Kernel::CopyString(char* dest, size_t size, const char* src)
{
    if (!size)
    {
        return false;
    }

    size_t i = 0;
    do
    {
        if (size <= i + 1)
        {
            dest[i] = 0;
            if (src[i])
            {
                return false;
            }
            else
            {
                return true;
            }
        }

        dest[i] = src[i];
    } while (src[i++]);

    return true;
}


// -----C standard library routines from newlib----- //
void *memcpy(void *s1, const void *s2, size_t n)
{
    unsigned char* d = (unsigned char*)s1;
    unsigned char* s = (unsigned char*)s2;
    for (unsigned i=0; i<n; i++)
        d[i] = s[i];
    return s1;
}

void *memset(void *s, int c, size_t n)
{
    unsigned char* b = (unsigned char*)s;
    for (unsigned i=0; i<n; i++)
        b[i] = (unsigned char)c;
    return s;
}

#define UNALIGNED(X, Y) \
  (((long)X & (sizeof (long) - 1)) | ((long)Y & (sizeof (long) - 1)))
#define DETECTNULL(X) (((X) - 0x01010101) & ~(X) & 0x80808080)

int strcmp(const char *s1, const char *s2)
{
  unsigned long *a1;
  unsigned long *a2;

  /* If s1 or s2 are unaligned, then compare bytes. */
  if (!UNALIGNED (s1, s2))
    {
      /* If s1 and s2 are word-aligned, compare them a word at a time. */
  a1 = (unsigned long*)s1;
  a2 = (unsigned long*)s2;
  while (*a1 == *a2)
    {
      /* To get here, *a1 == *a2, thus if we find a null in *a1,
     then the strings must be equal, so return zero.  */
      if (DETECTNULL (*a1))
    return 0;

      a1++;
      a2++;
    }

  /* A difference was detected in last few bytes of s1, so search bytewise */
      s1 = (char*)a1;
      s2 = (char*)a2;
    }

  while (*s1 != '\0' && *s1 == *s2)
    {
      s1++;
      s2++;
    }
  return (*(unsigned char *) s1) - (*(unsigned char *) s2);
}