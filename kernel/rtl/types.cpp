/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Type conversions
* Desktop Core Component
****************************************/

#include <rtl.h>
//using namespace Kernel;

char* RtlUnsignedIntegerToString(unsigned int val, unsigned int radix, unsigned int padding, bool prefix)
{
    char *p;                /* pointer to traverse string */
    char *firstdig;         /* pointer to first digit */
    char temp;              /* temp char */
    unsigned digval;        /* value of digit */
	static char buffer[256];
    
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
    } while (val > 0);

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

	return buffer;
}
