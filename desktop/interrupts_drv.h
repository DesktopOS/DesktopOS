/***************************************************************
* Desktop Advanced Operating System
* Interrupts Driver
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0018
***************************************************************/

#ifndef INTERRUPTS_H
#define INTERRUPTS_H

namespace interrupts
{
	int all_on(void);
	int irq_on(void);
	int nmi_on(void);
	int maskable_on(void);
	int request(char*, _adfs*, char*, int, int);
};

#endif