/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Memory architecture-specific support (amd64)
*   Muon Kernel Core Component
**********************************************************/
#include <algorithm>
#include <arch.h>
#include <boot.h>
#include <exceptions.h>
#include <io.h>
#include <memory.h>
using namespace Kernel;

uint8_t ArchSpecific::m_gdt[32];
ArchSpecific::GdtRegister ArchSpecific::m_gdtRegister = {31};
volatile ArchSpecific::Pte ArchSpecific::m_kernelPdpt[512];
volatile ArchSpecific::Pte ArchSpecific::m_kernelPml4[512];

ArchSpecific::Tss ArchSpecific::m_tss =
{
    0,
    reinterpret_cast<uint64_t>(Boot::m_initialStack) + 0x2000
};

void ArchSpecific::Initialize()
{
    
}

void* Memory::GetBaseKernelAddressSpace()
{
    return reinterpret_cast<void*>(0x8000000000000000);
}

void Memory::PageFault(unsigned error, void* address)
{
    /// \todo Implement.
    Panic("Page fault");
}

void* Memory::VirtualToPhysical(volatile void* address)
{
    throw NotImplementedException();
}