/***************************************************************
* Desktop Advanced Operating System
* Console Driver
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0019
***************************************************************/

#include "con_drv.h"

void console_drv::char_out(char chr)
{
	/* Print a character out to the console, and advanced the
		cursor. */
		
	/* Set the right frame buffer address. */
	unsigned short *pch;
	pch = frame_buffer + cursor_offset;
	switch (chr)
	{
		/* If newline, perform a carrage return and a linefeed. */
		case '\n':
			x = 0;
			y++;
			break;
		default:
		{
			/* Else, print the character and move the cursor forward
				1. */
			x++;
			*pch = (0x0700 | (unsigned short)chr);
		}
	}
	
	/* Set cursor position. */
	set_cursor_pos(x,y);
}

void console_drv::string_out(char* str)
{
	/* Feed characters in the string out to char_out 1 by 1 until
		we hit NULL. */
	for (int i = 0; ; i++)
	{
		if(str[i])
			char_out(str[i]);
		else
			return;
	}
}

void console_drv::init()
{
	/* Initialize variables and pointers. */
	console_port = CONSOLE_PORT;
	cursor_offset = 0;
	frame_buffer = (unsigned short*)FRAME_BUFFER;
	x = 0;
	y = 0;
}

void console_drv::set_cursor_pos(unsigned short chg_x, unsigned short chg_y)
{
	/* Set the cursor_offset variable and move the cursor. */
	x = chg_x;
	y = chg_y;
	cursor_offset = y * 80 + x;
	char name[128];
	
	io.out(console_port, 14);
	io.out(console_port + 1, (cursor_offset >> 8));
	io.out(console_port, 15);
	io.out(console_port + 1, (cursor_offset & 0xFF));
}

void _con_drv::fill_screen(char chr)
{
	/* Fill the screen with a character. */
	unsigned short filler = (0x0700 | (unsigned short)chr);
	for (int i = 0; i < 2000; i++)
		frame_buffer[i] = filler;
}

void _con_drv::clr_scr()
{
	/* Clear the screen, and send the cursor home. */
	fill_screen('\0');
	set_cursor_pos(0,0);
}

void ns_con_drv::request(char* req, _adfs* ptr, char* arg1, int arg2, int arg3)
{
	/* Request handler. */
	if (string.compare("fill_screen", req))
		con_drv.fill_screen(arg1[0]);
	if (string.compare("clr_scr", req))
		con_drv.clr_scr();
	if (string.compare("set_cursor_pos", req))
		con_drv.set_cursor_pos((unsigned short)arg2, (unsigned short)arg3);
	if (string.compare("char_out", req))
		con_drv.char_out(arg1[0]);
	if (string.compare("string_out", req))
		con_drv.string_out(arg1);
	if (string.compare("init", req))
		con_drv.init();
}