/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Runtime library
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

bool Desktop::CompareString(char* str1, char* str2)
{
	int i = 0;
	while (str1[i])
	{
		if (str1[i] != str2[i++])
			return false;
	}
	if (str2[i] != 0)
		return false;
	return true;
}

bool Desktop::ConcatenateString(char* dest, const char* src, unsigned size)
{
	if (!size)
		return false;

	unsigned i = 0, n = 0;
	while (dest[i++]);
	i--;

	do
	{
		if (size <= i + 1)
		{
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

void Desktop::Copy(void* src, void* dest, unsigned size)
{
	unsigned char* d = (unsigned char*)dest;
	unsigned char* s = (unsigned char*)src;
	for (unsigned i=0; i<size; i++)
		d[i] = s[i];
}

bool Desktop::CopyString(char* dest, const char* src, unsigned size)
{
	if (!size)
		return false;

	unsigned i = 0;
	do
	{
		if (size <= i + 1)
		{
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

unsigned Desktop::EndianFlip(const void* number)
{
	unsigned char* numPtr = (unsigned char*)number;
	unsigned h2 = (unsigned char)*(numPtr+3);
	unsigned h = (unsigned char)*(numPtr+2);
	unsigned l2 = (unsigned char)*(numPtr+1);
	unsigned l = (unsigned char)*(numPtr);
	unsigned newnum = (h2<<24) + (h<<16) + (l2<<8) + l;
	return newnum;
}

unsigned Desktop::EndianFlip24(const void* number)
{
	unsigned char* numPtr = (unsigned char*)number;
	unsigned h2 = (unsigned char)*(numPtr+2);
	unsigned h = (unsigned char)*(numPtr+1);
	unsigned l = (unsigned char)*(numPtr);
	unsigned newnum = (h2<<16) + (h<<8) + l;
	return newnum & 0xffffff;
}

unsigned short Desktop::EndianFlip16(const void* number)
{
	unsigned char* numPtr = (unsigned char*)number;
	unsigned h = (unsigned char)*(numPtr+1);
	unsigned l = (unsigned char)*(numPtr);
	unsigned newnum = (h<<8) + l;
	return newnum;
}

void Desktop::FillBuffer(void* src, unsigned char c, unsigned size)
{
	unsigned char* b = (unsigned char*)src;
	for (unsigned i=0; i<size; i++)
		b[i] = c;
}

void Desktop::PadString(char* src, char* dest, unsigned padding)
{
	unsigned i;
	bool zero = false;
	
	for (i=0; i<padding; i++)
	{
		if (src[i] == 0 || zero)
		{
			dest[i] = ' ';
			zero = true;
		}
		else
			dest[i] = src[i];
	}
	dest[i] = 0;
}

unsigned Desktop::StringLength(char* str)
{
	unsigned i = 0;
	while (str[i++] != 0);
	return i - 1;
}

char* Desktop::SubString(const char* str, char c)
{
	int i = 0;
	while (str[i])
	{
		if (str[i] == c)
			return (char*)(str + i);
		i++;
	}
	return 0;
}

int Desktop::ToInteger(char* string)
{
	int value = 0;
	int i = 0;
	char c;
	while ((c = string[i++]))
	{
		int digit = c - '0';
		if (digit < 0 || digit > 9)
			return 0;
		value *= 10;
		value += digit;
	}
	return value;
}

void Desktop::ToString(unsigned int val, char* buffer, int radix, int padding, bool prefix)
{
    char *p;                /* pointer to traverse string */
    char *firstdig;         /* pointer to first digit */
    char temp;              /* temp char */
    unsigned digval;        /* value of digit */
	int digits = 0;
    
	p = buffer;
    firstdig = p;           /* save pointer to first digit */

	if (prefix && radix==2)
		*p++ = 'b';

    do {
        digval = (unsigned) (val % radix);
        val /= radix;       /* get next digit */

        /* convert to ascii and store */
        if (digval > 9)
            *p++ = (char) (digval - 10 + 'a');  /* a letter */
        else
            *p++ = (char) (digval + '0');       /* a digit */
		digits++;
    } while (val > 0);

	if (padding && padding > digits)
	{
		for (int i=digits; i<padding; i++)
			*p++ = '0';
	}

	if (prefix && radix==16)
	{
		*p++ = 'x';
		*p++ = '0';
	}
	if (prefix && radix==8)
		*p++ = '0';

    /* We now have the digit of the number in the buffer, but in reverse
        order.  Thus we reverse them now. */

    *p-- = '\0';            /* terminate string; p points to last digit */

    do {
        temp = *p;
        *p = *firstdig;
        *firstdig = temp;   /* swap *p and *firstdig */
        --p;
        ++firstdig;         /* advance to next two digits */
    } while (firstdig < p); /* repeat until halfway */
}
