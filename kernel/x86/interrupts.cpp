/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Interrupt architecture-specific support (x86)
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <exceptions.h>
#include <io.h>
#include <kernel.h>
using namespace Kernel;

ArchSpecific::InterruptRequest ArchSpecific::m_idt[256] = {};
void* ArchSpecific::m_interruptContext[256] = {};
ThreadFunction ArchSpecific::m_interruptHandlers[256] = {};


///
/// \brief Floating point exception handler.
///
/// \throw InvalidOperationException    : Always thrown.
///
void ArchSpecific::InterruptHandlers::FloatingPointException()
{
    /// \todo Improve support.
    throw InvalidOperationException();
}

///
/// \brief Set up an interrupt handler.
///
/// \param number   : Interrupt number to handle.
/// \param isr      : Routine to service the interrupt.
/// \param type     : Type of interrupt to handle.
///
void ArchSpecific::SetInterruptHandler(int number, ThreadFunction isr, InterruptType type)
{
    unsigned short selector = 0x08;
    unsigned short settings = static_cast<unsigned short>(type);
    unsigned offset = reinterpret_cast<unsigned>(isr);

    asm volatile("movw %%cs,%0" :"=g"(selector));

    m_idt[number].low_offset = (offset & 0xFFFF);
    m_idt[number].selector = selector;
    m_idt[number].reserved = 0;
    m_idt[number].settings = settings;
    m_idt[number].high_offset = (offset >> 16);
}


///
/// \brief Initialize interrupt handling.
///
/// Sets up ISRs, IRQ handlers, PICs, and the IDT.
///
void Interrupts::Initialize()
{
    // Initialize PICs
    Port::Write8(0x20, 0x11);
    Port::Wait();
    Port::Write8(0xA0, 0x11);
    Port::Wait();
    Port::Write8(0x21, 0x20);
    Port::Wait();
    Port::Write8(0xA1, 0x28);
    Port::Wait();
    Port::Write8(0x21, 0x4);
    Port::Wait();
    Port::Write8(0xA1, 0x2);
    Port::Wait();
    Port::Write8(0x21, 0x01);
    Port::Wait();
    Port::Write8(0xA1, 0x01);
    Port::Wait();

    for (int i = 0; i < 256; i++)
    {
        ArchSpecific::m_interruptHandlers[i] = &ArchSpecific::InterruptHandlers::DefaultIsr;
    }

    for (int i = 17; i < 256; i++)
    {
        ArchSpecific::SetInterruptHandler(i, &ArchSpecific::InterruptHandlers::DefaultIsr, ArchSpecific::InterruptType::KernelTrap);
    }

    ArchSpecific::SetInterruptHandler(0, &ArchSpecific::InterruptHandlers::Isr0, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(2, &ArchSpecific::InterruptHandlers::Isr2, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(3, &ArchSpecific::InterruptHandlers::Isr3, ArchSpecific::InterruptType::UserTrap);
    ArchSpecific::SetInterruptHandler(4, &ArchSpecific::InterruptHandlers::Isr4, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(5, &ArchSpecific::InterruptHandlers::Isr5, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(6, &ArchSpecific::InterruptHandlers::Isr6, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(7, &ArchSpecific::InterruptHandlers::Isr7, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(8, &ArchSpecific::InterruptHandlers::Isr8, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(10, &ArchSpecific::InterruptHandlers::Isr10, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(11, &ArchSpecific::InterruptHandlers::Isr11, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(12, &ArchSpecific::InterruptHandlers::Isr12, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(13, &ArchSpecific::InterruptHandlers::Isr13, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(14, &ArchSpecific::InterruptHandlers::Isr14, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(16, &ArchSpecific::InterruptHandlers::Isr16, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(17, &ArchSpecific::InterruptHandlers::Isr17, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(18, &ArchSpecific::InterruptHandlers::Isr18, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(19, &ArchSpecific::InterruptHandlers::Isr19, ArchSpecific::InterruptType::KernelTrap);

    ArchSpecific::SetInterruptHandler(32, &ArchSpecific::InterruptHandlers::Irq0, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(33, &ArchSpecific::InterruptHandlers::Irq1, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(34, &ArchSpecific::InterruptHandlers::Irq2, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(35, &ArchSpecific::InterruptHandlers::Irq3, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(36, &ArchSpecific::InterruptHandlers::Irq4, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(37, &ArchSpecific::InterruptHandlers::Irq5, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(38, &ArchSpecific::InterruptHandlers::Irq6, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(39, &ArchSpecific::InterruptHandlers::Irq7, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(40, &ArchSpecific::InterruptHandlers::Irq8, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(41, &ArchSpecific::InterruptHandlers::Irq9, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(42, &ArchSpecific::InterruptHandlers::Irq10, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(43, &ArchSpecific::InterruptHandlers::Irq11, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(44, &ArchSpecific::InterruptHandlers::Irq12, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(45, &ArchSpecific::InterruptHandlers::Irq13, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(46, &ArchSpecific::InterruptHandlers::Irq14, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(47, &ArchSpecific::InterruptHandlers::Irq15, ArchSpecific::InterruptType::KernelInterrupt);

    ArchSpecific::SetInterruptHandler(80, &ArchSpecific::InterruptHandlers::Isr80, ArchSpecific::InterruptType::UserTrap);
    ArchSpecific::SetInterruptHandler(81, &ArchSpecific::InterruptHandlers::Isr81, ArchSpecific::InterruptType::KernelInterrupt);

    ArchSpecific::IdtRegister idtRegister;
    idtRegister.limit = 0x7FF;
    idtRegister.base = ArchSpecific::m_idt;
    asm volatile("lidt (%%eax) ": :"a" (&idtRegister));
}

///
/// \brief Register an interrupt handler.
///
/// \param number   : Interrupt number to handle.
/// \param handler  : Interrupt handler function.
///
/// \throw InvalidParameterException    : A handler was not specified.
/// \throw OutOfBoundsException         : Interrupt number was out of range.
///
void Interrupts::Register(int number, ThreadFunction handler, void* context)
{
    if ((number < 0) || (number > 255))
    {
        throw OutOfBoundsException();
    }
    else if (!handler)
    {
        throw InvalidParameterException();
    }

    ArchSpecific::m_interruptContext[number] = context;
    ArchSpecific::m_interruptHandlers[number] = handler;
    DbgPrintf("Registered handler %x for interrupt %u", handler, number);
}