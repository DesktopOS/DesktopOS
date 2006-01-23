/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Type conversions
* Desktop Core Component
****************************************/

#include <rtl.h>
using namespace Kernel;

void Runtime::ToString(unsigned int val, char* buffer, unsigned int radix, unsigned int padding, bool prefix)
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

int Runtime::ToInteger(char* string)
{
	int value = 0;
	int i = 0;
	char c;
	while (c = string[i++])
	{
		int digit = c - '0';
		if (digit < 0 || digit > 9)
			return 0;
		value *= 10;
		value += digit;
	}
	return value;
}
