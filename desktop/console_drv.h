/***************************************************************
* Desktop Advanced Operating System
* Console Driver
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0018
***************************************************************/

#ifndef CON_DRV_H
#define CON_DRV_H

#include "io_drv.h"
#include "string.h"
#include "adfs.h"

#define FRAME_BUFFER 0xFFCB8000
#define CONSOLE_PORT 0x03D4

namespace console_drv
{
	int init(void);
	int char_out(char);
	int string_out(char*);
	int clr_scr(void);
	int set_cursor_pos(unsigned short, unsigned short);
	unsigned short* frame_buffer;
	unsigned short x;
	unsigned short y;
	unsigned short cursor_offset;
	unsigned short console_port;
	int fill_screen(char);
	int request(char*, _adfs* = 0, char* = 0, int = 0, int = 0);
};

#endif