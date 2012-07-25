/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel panic (x86)
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <io.h>
#include <kernel.h>
using namespace Kernel;

unsigned short* ArchSpecific::m_panicFramebuffer = reinterpret_cast<unsigned short*>(0xc00b8000);
int ArchSpecific::m_panicX = 0;
int ArchSpecific::m_panicY = 0;


///
/// \brief Initialize serial debugging.
///
void Kernel::DebugInit()
{
#ifdef KDEBUG
    Port::Write8(0x3f8 + 1, 0x00);    // Disable all interrupts.
    Port::Write8(0x3f8 + 3, 0x80);    // Enable DLAB (set baud rate divisor).
    Port::Write8(0x3f8 + 0, 0x01);    // Set divisor to 3 (lo byte) 38400 baud.
    Port::Write8(0x3f8 + 1, 0x00);    //                  (hi byte)
    Port::Write8(0x3f8 + 3, 0x03);    // 8 bits, no parity, one stop bit.
    Port::Write8(0x3f8 + 2, 0xC7);    // Enable FIFO, clear them, with 14-byte threshold.
    Port::Write8(0x3f8 + 4, 0x0B);    // IRQs enabled, RTS/DSR set.
    DbgPrintf("Kernel serial debugging initialized");
#endif
}

///
/// \brief Initiate kernel panic.
///
/// Displays a red screen with an error message, and halts the system.
///
/// \param message  : Error message to display.
///
void Kernel::Panic(const char* message)
{
    // Disable interrupts.
    __asm__ ("cli");

    // Clear screen and initialize to a red background.
    for (int i = 0; i < 2000; i++)
    {
        ArchSpecific::m_panicFramebuffer[i] = ' ' | 0x4000;
    }

    ArchSpecific::PanicWrite("\n Desktop has encountered a problem. To prevent any damage to your data,\n all programs have been stopped.\n\n   ");
    ArchSpecific::PanicWrite(message);
    ArchSpecific::PanicWrite("\n\n Desktop Operating System, Version 1.0 Alpha\n");
    ArchSpecific::PanicWrite(" Copyright (C) 2003-2012 Andrew Harper. All rights reserved.");

    // Halt the CPU.
    while (true)
    {
        __asm__ ("hlt");
    }
}

///
/// \brief Write a message to the panic screen.
///
/// \param message  : Message to write.
///
void ArchSpecific::PanicWrite(const char* message)
{
    for (int i = 0; message[i]; i++)
    {
        PanicWriteChar(message[i]);
    }
}

///
/// \brief Write a character to the panic screen.
///
/// \param c    : Character to write.
///
void ArchSpecific::PanicWriteChar(char c)
{
    auto pChar = m_panicFramebuffer + m_panicY * 80 + m_panicX;
    switch (c)
    {
        case '\n':
            m_panicX = 0;
            m_panicY++;
            break;
        case 8:
            if (m_panicX)
            {
                m_panicX--;
                *(pChar - 1) = ' ' | 0x4f00;
            }
            else if (m_panicY)
            {
                m_panicY--;
                m_panicX = 79;
                *(pChar - 1) = ' ' | 0x4f00;
            }
            break;
        default:
            m_panicX++;
            *pChar = c | 0x4f00;
    }

    if (m_panicX > 79)
    {
        m_panicX = 0;
        m_panicY++;
    }
}

///
/// \brief Write a character to the serial port.
///
/// \param c    : Character to write.
///
void Kernel::SerialWrite(char c)
{
    // Wait for port to be ready.
    while (!(Port::Read8(0x3f8 + 5) & 0x20));

    Port::Write8(0x3f8, c);
}