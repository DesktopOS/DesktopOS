/***************************************************************
* Desktop Advanced Operating System
* Console Service
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0018
***************************************************************/

#ifndef CONSOLE_H
#define CONSOLE_H

#include "service_manager.h"
#include "string.h"
#include "adfs.h"

namespace console
{
	int start(void);
	int special_save(_adfs*);
	int special_stream_write(char*);
	int request(char*, _adfs*, char*, int, int);
};

#endif