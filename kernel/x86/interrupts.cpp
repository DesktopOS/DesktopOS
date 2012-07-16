/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Interrupt architecture-specific support (x86)
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <io.h>
#include <kernel.h>
using namespace Kernel;

ArchSpecific::InterruptRequest ArchSpecific::m_idt[256] = {};
ThreadFunction ArchSpecific::m_interruptHandlers[256] = {};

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
        ArchSpecific::m_interruptHandlers[i] = &DefaultIsr;
    }

    for (int i = 17; i < 256; i++)
    {
        ArchSpecific::SetInterruptHandler(i, &DefaultIsr, ArchSpecific::InterruptType::KernelTrap);
    }

    ArchSpecific::SetInterruptHandler(0, &isr0, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(1, &isr1, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(3, &isr3, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(4, &isr4, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(5, &isr5, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(6, &isr6, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(7, &isr7, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(8, &isr8, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(9, &isr9, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(10, &isr10, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(11, &isr11, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(12, &isr12, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(13, &isr13, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(14, &isr14, ArchSpecific::InterruptType::KernelTrap);
    ArchSpecific::SetInterruptHandler(16, &isr16, ArchSpecific::InterruptType::KernelInterrupt);

    ArchSpecific::SetInterruptHandler(32, &irq0, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(33, &irq1, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(34, &irq2, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(35, &irq3, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(36, &irq4, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(37, &irq5, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(38, &irq6, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(39, &irq7, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(40, &irq8, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(41, &irq9, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(42, &irq10, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(43, &irq11, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(44, &irq12, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(45, &irq13, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(46, &irq14, ArchSpecific::InterruptType::KernelInterrupt);
    ArchSpecific::SetInterruptHandler(47, &irq15, ArchSpecific::InterruptType::KernelInterrupt);

    ArchSpecific::SetInterruptHandler(80, &isr80, ArchSpecific::InterruptType::UserTrap);
    ArchSpecific::SetInterruptHandler(81, &isr81, ArchSpecific::InterruptType::KernelTrap);

    ArchSpecific::IdtRegister idtRegister;
    idtRegister.limit = 0x7FF;
    idtRegister.base = ArchSpecific::m_idt;
    asm volatile("lidt (%%eax) ": :"a" (&idtRegister));
}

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