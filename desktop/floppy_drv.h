/***************************************************************
* Desktop Advanced Operating System
* Floppy Driver
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0018
***************************************************************/

#ifndef FLOPPY_DRV_H
#define FLOPPY_DRV_H

#include "adfs.h"

namespace floppy_drv
{
	int off(void);
	int request(char*, _adfs*, char*, int, int);
};

#endif
