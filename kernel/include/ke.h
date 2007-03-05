/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Kernel support functions
* Desktop Core Component
****************************************/

#ifndef KE_H_131F181
#define KE_H_131F181

#include <ob.h>

extern "C" void isr();
extern "C" void isr0();
extern "C" void isr1();
extern "C" void isr3();
extern "C" void isr4();
extern "C" void isr5();
extern "C" void isr6();
extern "C" void isr7();
extern "C" void isr8();
extern "C" void isr9();
extern "C" void isr10();
extern "C" void isr11();
extern "C" void isr12();
extern "C" void isr13();
extern "C" void isr14();
extern "C" void isr16();
extern "C" void irq0();
extern "C" void irq1();
extern "C" void irq2();
extern "C" void irq3();
extern "C" void irq4();
extern "C" void irq5();
extern "C" void irq6();
extern "C" void irq7();
extern "C" void irq8();
extern "C" void irq9();
extern "C" void irq10();
extern "C" void irq11();
extern "C" void irq12();
extern "C" void irq13();
extern "C" void irq14();
extern "C" void irq15();
extern "C" void isr80();
extern "C" void isr81();
extern "C" void isr_divide_error();
extern "C" void isr_debug_exceptions();
extern "C" void isr_breakpoint();
extern "C" void isr_overflow();
extern "C" void isr_bounds_check();
extern "C" void isr_invalid_opcode();
extern "C" void isr_coprocessor_not_available();
extern "C" void isr_double_fault();
extern "C" void isr_coprocessor_segment_overrun();
extern "C" void isr_invalid_tss();
extern "C" void isr_segment_not_present();
extern "C" void isr_stack_exception();
extern "C" void isr_general_protection_exception(unsigned);
extern "C" void isr_coprocessor_error();
extern "C" void isr_keyboard();
extern "C" void isr_irq2();
extern "C" void isr_com2();
extern "C" void isr_com1();
extern "C" void isr_lpt2();
extern "C" void isr_floppy_disk_drive();
extern "C" void isr_lpt1();
extern "C" void isr_cmos_real_time_clock();
extern "C" void isr_irq9();
extern "C" void isr_irq10();
extern "C" void isr_irq11();
extern "C" void isr_mouse();
extern "C" void isr_numeric_coprocessor();
extern "C" void isr_hard_disk_drive();
extern "C" void isr_irq15();
extern "C" void isr_syscall();
extern "C" unsigned SystemCall(int, unsigned*);

extern "C"
{
	void KiSetupPanic();
	void KiPanicWrite(const char* message);
	void KiPanicWriteCharacter(char character);
	void MallocPanic();
}

namespace Kernel
{
	enum BetaStatus
	{
		VERSION_ALPHA_1 = 1,
		VERSION_BETA_1 = 100,
		VERSION_RC_1 = 1000,
		VERSION_FINAL = 10000
	};

	enum ProcessorType
	{
		ARCHITECTURE_INTEL_I386 = 386,
		PROCESSOR_AMD_UNKNOWN = 20000,
		PROCESSOR_AMD_UNKNOWN_686 = 26000,
		PROCESSOR_AMD_ATHLON = 26250,
		PROCESSOR_AMD_DURON = 26500,
		PROCESSOR_AMD_UNKNOWN_786 = 27000,
		PROCESSOR_AMD_ATHLON_64 = 27250,
		PROCESSOR_AMD_OPTERON = 27500,
		PROCESSOR_INTEL_UNKNOWN = 10000,
		PROCESSOR_INTEL_UNKNOWN_686 = 16000,
		PROCESSOR_INTEL_PENTIUM_PRO = 16250,
		PROCESSOR_INTEL_PENTIUM_II = 16500,
		PROCESSOR_INTEL_PENTIUM_III = 16750,
		PROCESSOR_INTEL_UNKNOWN_786 = 17000,
		PROCESSOR_INTEL_PENTIUM_4 = 17250,
		PROCESSOR_GENERIC_UNKNOWN = 30000,
		PROCESSOR_GENERIC_686 = 36000
	};

	struct Time
	{
		unsigned char second, minute, hour, day, month;
		int year;
	};

	typedef struct
	{
		unsigned eax, ebx, ecx, edx, esp, ebp, esi, edi;
		unsigned cr0, cr2, cr3;
		unsigned short cs, ds, es, fs, gs, ss;
	} Registers;

	struct SystemInfo
	{
		ProcessorType architecture;
		ProcessorType processor;
		unsigned totalMemory;
	};

	struct Version
	{
		unsigned major, minor, subminor;
		BetaStatus betaStatus;
	};
	
	void Breakpoint();
	void Debug(const char* message, unsigned num = 0);
	void IdleLoop();
	void Reboot();
	void GetRegisters(Registers*);
	void Panic(const char* message, unsigned param = 0);
	void SystemInit();

	extern "C"
	{
		void KeGetCurrentTime(Time* time);
		void KeGetSystemInformation(SystemInfo* info);
		unsigned KeGetUptime();
		unsigned KeGetVersion(Version* version);

		//void KiInitializeClock();
	}
}

#endif
