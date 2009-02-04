/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Input/output subsystem
* Desktop Core Component
****************************************/

#ifndef IO_H_131A37A
#define IO_H_131A37A

#include <list>
#include <object.h>

namespace Kernel
{
	enum Ring
	{
		Ring0 = 0x8E00, Ring3 = 0xEE00, NotPresent = 0xE00
	};

	struct InterruptRequest
	{
		unsigned short low_offset;
		unsigned short selector;
		unsigned short settings;
		unsigned short high_offset;
	} __attribute__ ((packed));

	struct InterruptTable
	{
		unsigned short limit;
		InterruptRequest *base;
	} __attribute__ ((packed));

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

	struct IoRequest
	{
		Device* device;
		Device* mainDevice;
		std::list<Device*>::iterator currentDevice;
	};

	Driver* CreateDriver(const std::string& name, int flags=0, void* start=0, unsigned size=0);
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

	extern "C"
	{
		void defaultIsr();
		unsigned GetInterruptStatus();
		unsigned char IoReadPort(unsigned short port);
		unsigned short IoReadPort16(unsigned short port);
		unsigned IoReadPort32(unsigned port);
		void IoWritePort(unsigned short port, unsigned char val);
		void IoWritePort16(unsigned short port, unsigned short val);
		void IoWritePort32(unsigned port, unsigned val);
		void IoWaitPort();
		unsigned SetInterruptStatus(unsigned enabled);
	}
}

#endif
