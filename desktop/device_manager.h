/***************************************************************
* Desktop Advanced Operating System
* Device Manager Service
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0018
***************************************************************/

#ifndef DEVICE_MANAGER_H
#define DEVICE_MANAGER_H

#include "service_manager.h"
#include "adfs.h"
#include "string.h"

namespace device_manager
{
	int start(void);
	int _start(_adfs*);
	int _init(_adfs*);
	int _stop(_adfs*);
	int request(char*, _adfs*, char*, int, int);
};

#endif