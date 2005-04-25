/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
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
extern "C" void isr_page_fault(unsigned int error, int address);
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

	typedef struct
	{
		unsigned eax, ebx, ecx, edx, esp, ebp, esi, edi;
		unsigned cr0, cr2, cr3;
		unsigned short cs, ds, es, fs, gs, ss;
	} Registers;

	enum Ring
	{
		Ring0 = 0x8E00, Ring3 = 0xEE00, NotPresent = 0xE00
	};

	void IdleLoop();
	void IoEnableInterrupts();
	void IoDisableInterrupts();
	void Reboot();
	void GetRegisters(Registers*);
	void SystemInit();

	class Interrupts
	{
	public:
		Interrupts();
		void AddInterrupt(int number, void (*handler)(), Ring ring);
		void LoadInterruptTable();
		void InitPIC();
	private:
		static InterruptTable table;
		static InterruptRequest request[256];
	};

	class Mutex : public Object
	{
	public:
		Mutex(char*);
		Status Wait();
		Status Close();
	};

	Mutex* AcquireMutex(char*);
	void ReleaseMutex(Mutex*);
}

#endif
