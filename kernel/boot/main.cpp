/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel initialization
*   Desktop Kernel Core Component
**********************************************************/
#include <arch.h>
#include <boot.h>
#include <io.h>
#include <kernel.h>
#include <memory.h>
#include <object.h>
#include <process.h>
using namespace Kernel;

void* Boot::m_initialStack[1024];
extern "C" void _locale_init();
char **__environ = 0;
weak_alias(__environ, environ)


///
/// \brief Kernel initialization routine.
///
/// Initializes various subsystems, creates object directories, and creates the
/// System process, system init thread, and idle thread.
///
/// \param magic        : Multiboot2 magic number.
/// \param multiboot    : Start of Multiboot2 tag structures.
///
void Boot::Startup(unsigned magic, multiboot_tag* multiboot)
{
    _locale_init();
    _stdio_init();
    DebugInit();

    DbgPrintf("magic=%x, multiboot=%p", magic, multiboot);

    if (magic != 0x36d76289)
    {
        Panic("Desktop must be loaded by a Multiboot2-compliant boot loader");
    }

    m_multibootInfo = multiboot;
    Boot::ParseMultibootInfo();

    if (Memory::GetTotal() < (16 * 1024 * 1024))
    {
        Panic("Desktop requires at least 16 MB of memory");
    }

    ArchSpecific::Initialize();
    Boot::ParseMemoryMap();

    std::set_terminate(&TerminateHandler);
    Panic("DONE");
    // Set up the object manager, and create initial directories.
    ObjectManager::Initialize();
    Object::Create("/System", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Devices", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Drivers", CreateObjectFlags::Directory, CreateObjectMode::CreateOnly);
    Object::Create("/System/Processes",
                   CreateObjectFlags::Directory,
                   CreateObjectMode::CreateOnly);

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