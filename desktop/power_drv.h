/***************************************************************
* Desktop Advanced Operating System
* Power Driver
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0018
***************************************************************/

#ifndef POWER_H
#define POWER_H

namespace power_drv
{
	int halt(void);
	int request(char*, _adfs*, char*, int, int);
};

#endif