/***************************************************************
* Desktop Advanced Operating System
* console.cpp
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0003
***************************************************************/

#include "console.h"

extern _string string;
_console console;

void _console::start()
{
	/* Makes a duplicate of /services/Console in /devices/console. */
	_adfs con;
	char _name[256];
	string.copy("/services/Console", _name);
	con.name = _name;
	con.open();
	string.copy("/devices/console", _name);
	con.name = _name;
	con.create();
}

void _console::special_save(_adfs* ptr)
{
	/* Opens '/drivers/console', clears the screen, and outputs
		contents, starting at cursor position 0, 0. */
	_adfs con;
	char _name[256];
	string.copy("/drivers/console", _name);
	con.name = _name;
	con.open();
	con.request("clr_scr", 0, 0, 0, 0);
	con.request("string_out", 0, ptr->contents, 0, 0);
}

void _console::special_stream_write(char* str)
{
	/* Streams str out to /drivers/console. */
	_adfs con;
	char _name[256];
	string.copy("/drivers/console", _name);
	con.name = _name;
	con.open();
	con.request("string_out", 0, str, 0, 0);
}

void ns_console::request(char* req, _adfs* ptr, char* arg1, int arg2, int arg3)
{
	/* Request handler. */
	if(string.compare("start", req))
		console.start();
	if(string.compare("special_stream_write", req))
		console.special_stream_write(arg1);
	if(string.compare("special_save", req))
		console.special_save(ptr);
}