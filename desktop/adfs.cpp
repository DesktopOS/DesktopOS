/***************************************************************
* Desktop Advanced Operating System
* adfs.cpp
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0003
***************************************************************/

#include "adfs.h"
#include "string.h"
#include "service_manager.h"

extern _service_manager service_manager;
extern _string string;

static _adfs adfs_object[16];

void ns_adfs::request(char* req, _adfs* ptr, char* arg1, int arg2, int arg3)
{
}

_adfs::_adfs()
{
	/* Initialize all variables and pointers to NULL. */
	char _name[256];
	char _cont[512];
	string.copy("", _name);
	name = _name;
	contents = _cont;
	request = 0;
	attributes = 0;
}

void _adfs::create()
{
	/* Find the first available adfs_object. */
	for(int i = 0; i < 16; i++)
		if(string.compare("", adfs_object[i].name))
		{
			inode = i;
			goto out_of_loop;
		}
out_of_loop:
	
	/* Save the object. */
	save();
}

void _adfs::open()
{
	/* Find the adfs_object with a matching name. */
	for(int i = 0; i < 16; i++)
		if(string.compare(adfs_object[i].name, name))
		{
			/* Fill in our object with that information. */
			attributes = adfs_object[i].attributes;
			inode = adfs_object[i].inode;
			if (!(attributes & WRITE_ONLY))
				contents = adfs_object[i].contents;
			request = adfs_object[i].request;
		}
}

void _adfs::save()
{
	/* Save our object into the adfs_object structure. */
	adfs_object[inode].name = name;
	adfs_object[inode].inode = inode;
	adfs_object[inode].contents = contents;
	adfs_object[inode].request = request;
	adfs_object[inode].attributes = attributes;
	
	/* If the following statements are true:
			1) This is a stream write.
			2) The NO_SPECIAL_SAVE_ON_STREAM_WRITE attribute is set.
			3) This is a service or a driver.
		Then we will call the custom stream write routine. */
	if (!((attributes & IS_STREAM_WRITE) && (attributes & NO_SPECIAL_SAVE_ON_STREAM_WRITE)))
		if (request)
			request("special_save", this, 0, 0, 0);
	
	/* If IS_STREAM_WRITE is set, remove it and save. */
	if (attributes & IS_STREAM_WRITE)
	{
		attributes ^= IS_STREAM_WRITE;
		adfs_object[inode].attributes = attributes;
	}
}

void _adfs::stream_write(char* str)
{
	/* Add this stream to contents. */
	char tmp[512];
	string.combine(contents, str, tmp);
	contents = tmp;
	
	/* Set the IS_STREAM_WRITE attribute and save. */
	attributes |= IS_STREAM_WRITE;
	save();
	
	/* If this is a service or a driver, call
		special_stream_write. */
	if (request)
		request("special_stream_write", this, str, 0, 0);
}