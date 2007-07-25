/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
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

		Status (*control)(void*, int, unsigned, unsigned, unsigned, unsigned);
		Status (*mount)(void*, void*, const char*);
		Status (*read)(void*, char* buffer, fileoffset length, unsigned flags, fileoffset start);
		Object* (*query)(void*, void*, QueryType, char*, int, unsigned);
		Status (*write)(void*, const char*, int start, int length);
	};

	class Device : public Object
	{
	public:
		Device(const char* name, Driver* driver);
		Status Attach(Device* filter, AttachPosition position = ATTACH_TOP);
		Status Control(int code, unsigned param1 = 0, unsigned param2 = 0, unsigned param3 = 0, unsigned param4 = 0);
		Object* Query(void* object, QueryType type=QUERY_OPEN, char* buffer = 0, int length = -1, unsigned start = 0);
		Status Read(char* buffer, fileoffset length, unsigned flags = 0, fileoffset start = 0);
		Status Write(const char* text, int start=0, int length=-1);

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

	Status IoAttachDeviceByHandle(unsigned attachTo, unsigned filter, AttachPosition position = ATTACH_TOP);
	Status IoControlNextDevice(IoRequest* ioreq, int code, unsigned param1 = 0, unsigned param2 = 0, unsigned param3 = 0, unsigned param4 = 0);
	void IoDisableInterrupts();
	void IoEnableInterrupts();
	Object* IoQueryNextDevice(IoRequest* ioreq, void* object, QueryType type, char* buffer, int length, unsigned start);
	Status IoReadNextDevice(IoRequest* ioreq, char* buffer, int length, unsigned start);
	Status IoWriteNextDevice(IoRequest* ioreq, const char* text, int start=0, int length=-1);

	namespace Io
	{
		extern "C"
		{
			void AddInterrupt(int number, void (*handler)(), Ring ring);
			Status Control(unsigned, int, unsigned, unsigned, unsigned, unsigned);
			void LoadInterruptTable();
			void InitializeInterrupts();
			void RegisterInterrupt(int number, void (*handler)());
		}
	}
}

#endif
