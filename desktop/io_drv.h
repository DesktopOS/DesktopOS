/***************************************************************
* Desktop Advanced Operating System
* IO Driver
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0018
***************************************************************/

#ifndef IO_H
#define IO_H

namespace io_drv
{
	int out(unsigned short, unsigned short);
	int request(char*, _adfs*, char*, int, int);
};

#endif