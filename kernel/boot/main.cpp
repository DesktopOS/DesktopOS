/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel initialization
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <boot.h>
#include <const.h>
#include <exception>
#include <io.h>
#include <kernel.h>
#include <memory.h>
#include <process.h>
using namespace Kernel;

void* Boot::m_initialStack[1024] = { reinterpret_cast<void*>(0x90909090) };
int KeInterruptDisableCount = 1;


/**
 * Main startup code for Desktop OS. Initializes the memory manager, object
 * manager, interrupts, and scheduler. In addition, it creates the console and
 * port objects, and sets the timer frequency.
 *
 * Parameters:
 *	info - pointer to the multiboot information structure passed by the
 *		bootloader. Contains important information such as amount of physical
 *		memory present.
 *
 * Technically returns an error code, but this function never returns. It sits
 * in an idle loop until the scheduler switches to the system initialization
 * thread.
 */
extern "C" void startup(unsigned magic, multiboot_tag* multiboot)
{
    DebugInit();

    if (magic != 0x36d76289)
    {
        Panic("Desktop must be loaded by a Multiboot2-compliant boot loader");
    }

    Boot::ParseMultibootInfo(multiboot);
    if (Memory::GetTotal() < (16 * 1024 * 1024))
    {
        Panic("Desktop requires at least 16 MB of memory");
    }

    ArchSpecific::Initialize();
    Memory::InitializePhysical();

    std::set_terminate(&TerminateHandler);

    // Set up the object manager, and create a few initial directories.
    ObjectManager::Initialize();
    Object::Create("/System", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Drivers", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Events", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Mappings", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Timers", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Processes",
                   CreateObjectFlags::Directory,
                   CreateObjectMode::CreateOnly);
    Object::Create("/System/Devices", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Devices/Layered",
                   CreateObjectFlags::Directory,
                   CreateObjectMode::CreateOnly);

    // Set the timer to fire once every 10 ms. This will be used for timers, as
    // well as for multitasking.
    Port::Write8(0x43, 0x36);
    Port::Write8(0x40, 11931 & 0xFF);
    Port::Write8(0x40, 11931 >> 8);

    // First, some interrupt handlers will be added. Then, we will load the
    // Interrupt Descriptor Table and enable interrupts.
    Interrupts::Initialize();

    // Initialize the scheduler, and add an idle thread.
    Scheduler::Initialize();
    Process::Create("");
    Thread::Create(&Scheduler::IdleThread)->SetPriority(Thread::Priority::Idle);
    Thread::Create(&Boot::SystemInit);

    // Enable interrupts so task switching can occur.
    Interrupts::Enable();

    // Now that there are kernel threads running, our work here is done. Just
    // loop until the timer interrupt fires for the first time.
    while (true);
}