/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Input/output subsystem
* Desktop Core Component
****************************************/

#ifndef IO_H_131A37A
#define IO_H_131A37A

#include <ob.h>
#include <rtl.h>
#include <list>

extern "C" void defaultIsr();

extern "C"
{
	unsigned IoGetInterruptStatus();
	unsigned IoSetInterruptStatus(unsigned enabled);
	unsigned char IoReadPort(unsigned short port);
	unsigned short IoReadPort16(unsigned short port);
	unsigned IoReadPort32(unsigned port);
	void IoWritePort(unsigned short port, unsigned char val);
	void IoWritePort16(unsigned short port, unsigned short val);
	void IoWritePort32(unsigned port, unsigned val);
	void IoWaitPort();
}

namespace Kernel
{
	typedef struct
	{
		unsigned short low_offset;
		unsigned short selector;
		unsigned short settings;
		unsigned short high_offset;
	} __attribute__ ((packed)) InterruptRequest;

	typedef struct
	{
		unsigned short limit;
		InterruptRequest *base;
	} __attribute__ ((packed)) InterruptTable;

	class Driver : public Object
	{
	public:
		Driver(const char* name, int flags=0, unsigned start=0, unsigned size=0);

		int (*control)(void*, int, int, int, int, int, int);
		Status (*mount)(void*, void*, const char*);
		fileoffset (*read)(void*, char* buffer, fileoffset length, fileoffset start);
		fileoffset (*query)(void*, void*, QueryType, void*, fileoffset, fileoffset);
		fileoffset (*write)(void*, const char* buffer, fileoffset length, fileoffset start);
	};

	class Device : public Object
	{
	public:
		Device(const char* name, Driver* driver);
		Status Attach(Device* filter, AttachPosition position = ATTACH_TOP);
		int Control(int code, int param1 = 0, int param2 = 0, int param3 = 0, int param4 = 0, int param5 = 0);
		fileoffset Query(void* object, QueryType type=QUERY_OPEN, void* buffer = 0, fileoffset length = -1, fileoffset start = 0);
		fileoffset Read(char* buffer, fileoffset length, fileoffset start = 0);
		fileoffset Write(const char* buffer, fileoffset length=-1, fileoffset start=0);

		Driver* driver;
		std::list<Device*> stack;
	};

	typedef struct
	{
		Device* device;
		Device* mainDevice;
		std::list<Device*>::iterator currentDevice;
	} IoRequest;

	enum Ring
	{
		Ring0 = 0x8E00, Ring3 = 0xEE00, NotPresent = 0xE00
	};

	void IoAddInterrupt(int number, void (*handler)(), Ring ring);
	int IoControlNextDevice(IoRequest* ioreq, int code, int param1 = 0, int param2 = 0, int param3 = 0, int param4 = 0, int param5 = 0);
	fileoffset IoQueryNextDevice(IoRequest* ioreq, void* object, QueryType type, void* buffer, fileoffset length, fileoffset start);
	fileoffset IoReadNextDevice(IoRequest* ioreq, char* buffer, fileoffset length, fileoffset start);
	void IoRegisterInterrupt(int number, void (*handler)());
	fileoffset IoWriteNextDevice(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start);
	void PrvInitializeInterrupts();
	void PrvLoadInterruptTable();
	Status SysAttachDevice(unsigned attachTo, unsigned filter, AttachPosition position = ATTACH_TOP);
	int SysControlDevice(int handle, int code, int param1, int param2, int param3, int param4, int param5);
}

#endif
