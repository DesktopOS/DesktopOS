/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2010 Andrew Harper
*
* Private kernel support functions
* Desktop Core Component
****************************************/

#ifndef KE_H_132B416
#define KE_H_132B416

namespace Kernel { namespace Private
{
	struct InterruptRequest
	{
		unsigned short low_offset;
		unsigned short selector;
		unsigned char reserved;
		unsigned char settings;
		unsigned short high_offset;
	} __attribute__ ((packed));

	struct InterruptTable
	{
		unsigned short limit;
		InterruptRequest *base;
	} __attribute__ ((packed));

	namespace GateType
	{
		enum Enum
		{
			KernelInterrupt = 0x8F, //0x8E,
			KernelTrap = 0x8F,
			UserTrap = 0xEF
		};
	}

    void InitializeArch();
	void SetInterruptHandler(int number, void(*handler)(), GateType::Enum gateType);
} }

#endif
