/***************************************************************
* Desktop Advanced Operating System
* ADFS Service
* Copyright (C) 2000 Andrew Harper
* Version 1.00.0018
***************************************************************/

#ifndef ADFS_H
#define ADFS_H

#define SERVICE 0x1
#define SRV_STARTED 0x2
#define READ_ONLY 0x4
#define DIRECTORY 0x8
#define DRIVER 0x10
#define DRV_STARTED 0x20
#define WRITE_ONLY 0x40
#define IS_STREAM_WRITE 0x80
#define NO_SPECIAL_SAVE_ON_STREAM_WRITE 0x100

#include "string.h"
#include "service_manager.h"

class object
{
public:
	_adfs(void);
	char name[256];
	char contents[512];
	unsigned int inode;
	unsigned int attributes;
	int create(void);
	int open(void);
	int save(void);
	int start(void);
	int stop(void);
	int init(void);
	int (*request)(char*, _adfs*, char*, int, int);
	int stream_write(char*);
};

namespace adfs
{
	int request(char*, _adfs*, char*, int, int);
};

#endif