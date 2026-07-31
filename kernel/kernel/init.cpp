/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

extern void *StartAp16;
extern void *StartApEnd;

namespace Desktop::Kernel::Boot
{

    struct CpuidRegisters
    {
        uint32_t eax;
        uint32_t ebx;
        uint32_t ecx;
        uint32_t edx;
    };

    GdtRegister GdtRegister =
        {
            .Limit = sizeof(GdtBsp) - 1};

    struct IdtRegister
    {
        uint16_t Limit;
        uint64_t Base;
    } Packed(2);

    IdtRegister IdtRegister =
        {
            .Base = reinterpret_cast<uint64_t>(Idt),
            .Limit = sizeof(Idt) - 1};

    uintptr_t InitialStack[0x600] Aligned(PageSize);

    static void InitializeRealtimeClock();

    static void CalibrateTimer()
    {
        assert(!ApicCyclesInOneMillisecond);
        assert(!TscCyclesInOneMicrosecond);

        //
        // Disable speaker and enable timer 2.
        //
        constexpr uint16_t controlPortB = 0x61;
        WritePort8(controlPortB, (ReadPort8(controlPortB) & ~2) | 1);

        //
        // Disable timer 0.
        //
        constexpr uint16_t counter0 = 0x40;
        constexpr uint16_t picControl = 0x43;
        WritePort8(picControl, 0x30);
        WritePort8(counter0, 0);
        WritePort8(counter0, 0);

        //
        // Set PIT to use counter 2 in binary counter mode with 2x read/write, in one-shot mode.
        //
        WritePort8(picControl, 0xb0);

        //
        // 32 ms is represented by 1193181.7 Hz/(1000 ms / 32 ms) = 38182. Setting this value starts the
        // timer.
        //
        constexpr uint16_t counter2 = 0x42;
        WritePort8(counter2, 0x26);
        WritePort8(counter2, 0x95);

        auto start = __rdtsc();

        //
        // Start the APIC timer.
        //
        WriteApicRegister(ApicRegister::InitialCount, 0xffffffff);

        //
        // Loop until PIT triggers.
        //
        while ((ReadPort8(controlPortB) & 0x20) == 0)
            ;

        TscCyclesInOneMicrosecond = __rdtsc() - start;
        TscCyclesInOneMicrosecond /= 32000;

        //
        // Capture the current count and turn off the timer.
        //
        ApicCyclesInOneMillisecond = (0xffffffff - ReadApicRegister(ApicRegister::CurrentCount)) / 32;
        WriteApicRegister(ApicRegister::InitialCount, 0);
        DbgPrintf("1 ms: %u APIC cycles (divided by 16)", ApicCyclesInOneMillisecond);
        DbgPrintf("1 us: %lu TSC cycles", TscCyclesInOneMicrosecond);
    }

    static void Cpuid(unsigned code, CpuidRegisters *cpuid)
    {
        asm volatile("cpuid" : "=a"(cpuid->eax), "=b"(cpuid->ebx), "=c"(cpuid->ecx), "=d"(cpuid->edx) : "a"(code));
    }

    static void InitializeProcessor()
    {
        //
        // Initialize the PAT as follows:
        //
        // PAT0 = write-back
        // PAT1 = write-through
        // PAT2 = uncacheable
        // PAT3 = strong-uncacheable
        // PAT4 = write-combine
        // PAT5 = write-through
        // PAT6 = uncacheable
        // PAT7 = strong-uncacheable
        //
        WriteMsr(0xc0000277, 0x0007040100070406);

        if (StartApData->Pcb->Number != 0)
        {
            asm volatile("lidtq %0" ::"m"(IdtRegister));
        }

        DbgPrintf("Processor %u (apic id %hhu) initialized", StartApData->Pcb->Number, StartApData->Pcb->ApicId);

        //
        // Set up the GS segment to point to the PCB.
        //
        constexpr uint32_t IA32_GS_BASE = 0xc0000101;
        constexpr uint32_t IA32_KERNEL_GS_BASE = 0xc0000102;
        WriteMsr(IA32_GS_BASE, reinterpret_cast<uint64_t>(StartApData->Pcb));
        WriteMsr(IA32_KERNEL_GS_BASE, reinterpret_cast<uint64_t>(StartApData->Pcb));

        //
        // Enable the APIC.
        //
        WriteApicRegister(ApicRegister::SpuriousInterruptVector,
                          ReadApicRegister(ApicRegister::SpuriousInterruptVector) | 0x100);

        //
        // Unmask the timer, set to one-shot mode, and specify vector d0.
        //
        WriteApicRegister(ApicRegister::LvtTimer, 0xd0);

        //
        // Set the timer divide register to divide by 16.
        //
        WriteApicRegister(ApicRegister::DivideConfiguration, 3);

        if (CurrentPcb()->Number == 0)
        {
            CalibrateTimer();
            InitializeRealtimeClock();
        }

        //
        // Enable interrupts.
        //
        asm volatile("sti");

        //
        // Create the idle thread (if this is an AP) and invoke the scheduler.
        //
        if (CurrentPcb()->Number != 0)
        {
            CurrentPcb()->IdleThread = Thread::Create(IdleThread,
                                                      const_cast<bool *>(&StartApData->InitFinished));

            CurrentPcb()->IdleThread->SetPriority(Thread::Priority::Idle);
            InvokeScheduler(-1);
        }
    }

    static void InitializeRealtimeClock()
    {
        constexpr uint16_t cmosControl = 0x70;
        constexpr uint16_t cmosData = 0x71;

        tm now;
        tm prev = {};
        now.tm_isdst = -1;

        for (;;)
        {
            //
            // Loop until there is no update in progress.
            //
            do
            {
                WritePort8(cmosControl, 0x8a);
            } while (ReadPort8(cmosData) & 0x80);

            WritePort8(cmosControl, 0x80);
            now.tm_sec = ReadPort8(cmosData);

            WritePort8(cmosControl, 0x82);
            now.tm_min = ReadPort8(cmosData);

            WritePort8(cmosControl, 0x84);
            now.tm_hour = ReadPort8(cmosData);

            WritePort8(cmosControl, 0x87);
            now.tm_mday = ReadPort8(cmosData);

            WritePort8(cmosControl, 0x88);
            now.tm_mon = ReadPort8(cmosData);

            WritePort8(cmosControl, 0x89);
            now.tm_year = ReadPort8(cmosData);

            //
            // Data can change between register reads and become inconsistent, so ensure that the same
            // information has been read twice before proceeding.
            //
            if ((prev.tm_sec == now.tm_sec) && (prev.tm_min == now.tm_min) &&
                (prev.tm_hour == now.tm_hour) && (prev.tm_mday == now.tm_mday) &&
                (prev.tm_mon == now.tm_mon) && (prev.tm_year == now.tm_year))
            {
                break;
            }

            prev.tm_sec = now.tm_sec;
            prev.tm_min = now.tm_min;
            prev.tm_hour = now.tm_hour;
            prev.tm_mday = now.tm_mday;
            prev.tm_mon = now.tm_mon;
            prev.tm_year = now.tm_year;
        }

        WritePort8(cmosControl, 0xb);
        auto statusB = ReadPort8(cmosData);
        if (!(statusB & 4))
        {
            //
            // Convert from BCD.
            //
            now.tm_sec = (now.tm_sec & 0xf) + ((now.tm_sec / 16) * 10);
            now.tm_min = (now.tm_min & 0xf) + ((now.tm_min / 16) * 10);
            now.tm_hour = ((now.tm_hour & 0xf) + (((now.tm_hour & 0x70) / 16) * 10)) | (now.tm_hour & 0x80);
            now.tm_mday = (now.tm_mday & 0xf) + ((now.tm_mday / 16) * 10);
            now.tm_mon = (now.tm_mon & 0xf) + ((now.tm_mon / 16) * 10);
            now.tm_year = (now.tm_year & 0xf) + ((now.tm_year / 16) * 10);
        }

        if (!(statusB & 2) && (now.tm_hour & 0x80))
        {
            //
            // Convert from 12 hour clock.
            //
            now.tm_hour = ((now.tm_hour & 0x7f) + 12) % 24;
        }

        now.tm_year += 100;

        RealtimeClockOffset = mktime(&now) * 1000 - GetMonotonicTicks();
        DbgPrintf("Time from epoch is %lu seconds", GetRealtimeClock() / 1000);
    }

    static void StartProcessor(uint8_t apicId)
    {
        SendIpi(0, apicId, ApicDeliveryMode::Init);

        StartApData->InitFinished = false;

        //
        // Allocate a PCB for the processor.
        //
        StartApData->Pcb = new ProcessorControlBlock(NumProcessors++);
        Processors->push_back(StartApData->Pcb);
        StartApData->Pcb->ApicId = apicId;
        StartApData->Pcb->CurrentProcess = CurrentPcb()->CurrentProcess;
        StartApData->Pcb->PageDirectory = StartApData->PageDirectory;

        //
        // Initialize hyperspace.
        //
        InitializeHyperspace(StartApData->Pcb);

        //
        // Allocate the TSS and panic stack.
        //
        auto tss = new Tss();
        tss->Ist1 = AddPtr(AllocatePool(3 * PageSize, MemoryPermissions::ReadWrite), 0x2ff0);
        StartApData->Pcb->Tss = tss;

        //
        // Create a GDT based on the BSP GDT, and set up the TSS descriptor.
        //
        StartApData->Gdtr.Base = offsetof(ApStartupData, TempGdt) + 0x9000;
        StartApData->Gdt = reinterpret_cast<uint32_t *>(memalign(16, sizeof(GdtBsp)));
        auto tssAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(tss));
        StartApData->TempGdt[8] = (tssAddr << 16) | 0x67;
        StartApData->TempGdt[9] = ((tssAddr >> 16) & 0xff) | 0x8900 | (tssAddr & 0xff000000);
        StartApData->TempGdt[10] = static_cast<uint32_t>(reinterpret_cast<uint64_t>(tss) >> 32);
        StartApData->TempGdt[11] = 0;
        memcpy(StartApData->Gdt, StartApData->TempGdt, sizeof(StartApData->TempGdt));

        //
        // TODO: Sleep 10 ms.
        //

        SendIpi(reinterpret_cast<uintptr_t>(StartApCode) / PageSize, apicId, ApicDeliveryMode::StartUp);

        while (!StartApData->InitFinished)
        {
            _mm_pause();
        }
    }

    void InitializeExceptionHandling()
    {
        new (&Idt[0]) IdtEntry(IdtEntry::Type::Trap, Exception00);
        new (&Idt[1]) IdtEntry(IdtEntry::Type::Trap, Exception01);
        new (&Idt[2]) IdtEntry(IdtEntry::Type::Interrupt, NmiInterrupt, 0, 1);
        new (&Idt[3]) IdtEntry(IdtEntry::Type::Trap, Exception03);
        new (&Idt[4]) IdtEntry(IdtEntry::Type::Trap, Exception04);
        new (&Idt[5]) IdtEntry(IdtEntry::Type::Trap, Exception05);
        new (&Idt[6]) IdtEntry(IdtEntry::Type::Trap, Exception06);
        new (&Idt[7]) IdtEntry(IdtEntry::Type::Trap, Exception07);
        new (&Idt[8]) IdtEntry(IdtEntry::Type::Interrupt, Exception08, 0, 1);
        new (&Idt[0xa]) IdtEntry(IdtEntry::Type::Trap, Exception0a);
        new (&Idt[0xb]) IdtEntry(IdtEntry::Type::Trap, Exception0b);
        new (&Idt[0xc]) IdtEntry(IdtEntry::Type::Trap, Exception0c);
        new (&Idt[0xd]) IdtEntry(IdtEntry::Type::Trap, Exception0d);
        new (&Idt[0xe]) IdtEntry(IdtEntry::Type::Trap, Exception0e);
        new (&Idt[0x10]) IdtEntry(IdtEntry::Type::Trap, Exception10);
        new (&Idt[0x11]) IdtEntry(IdtEntry::Type::Trap, Exception11);
        new (&Idt[0x12]) IdtEntry(IdtEntry::Type::Interrupt, Exception12, 0, 1);
        new (&Idt[0x13]) IdtEntry(IdtEntry::Type::Trap, Exception13);
        new (&Idt[0x14]) IdtEntry(IdtEntry::Type::Trap, Exception14);
        new (&Idt[DpcVector]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt20);
        new (&Idt[SchedulerVector]) IdtEntry(IdtEntry::Type::Interrupt, SchedulerInterrupt);
        new (&Idt[Irq0Vector]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt30);
        new (&Idt[Irq0Vector + 1]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt31);
        new (&Idt[Irq0Vector + 2]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt32);
        new (&Idt[Irq0Vector + 3]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt33);
        new (&Idt[Irq0Vector + 4]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt34);
        new (&Idt[Irq0Vector + 5]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt35);
        new (&Idt[Irq0Vector + 6]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt36);
        new (&Idt[Irq0Vector + 7]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt37);
        new (&Idt[Irq0Vector + 8]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt38);
        new (&Idt[Irq0Vector + 9]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt39);
        new (&Idt[Irq0Vector + 0xa]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt3a);
        new (&Idt[Irq0Vector + 0xb]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt3b);
        new (&Idt[Irq0Vector + 0xc]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt3c);
        new (&Idt[Irq0Vector + 0xd]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt3d);
        new (&Idt[Irq0Vector + 0xe]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt3e);
        new (&Idt[Irq0Vector + 0xf]) IdtEntry(IdtEntry::Type::Interrupt, Interrupt3f);
        new (&Idt[0xd0]) IdtEntry(IdtEntry::Type::Interrupt, Interruptd0);
        new (&Idt[IpiVector]) IdtEntry(IdtEntry::Type::Interrupt, Interrupte0);
        new (&Idt[0xff]) IdtEntry(IdtEntry::Type::Interrupt, SpuriousInterrupt);
        asm volatile("lidtq %0" ::"m"(IdtRegister));

        std::set_terminate(&TerminateHandler);

        for (int i = 0; i < countof(IsrListLock); ++i)
        {
            new (&IsrListLock[i]) Spinlock(static_cast<Irql>((Irq0Vector + i) >> 4));
        }
    }

    void InitializeKernel()
    {
        CpuidRegisters cpuid;
        Cpuid(0, &cpuid);

        Processors = new std::vector<ProcessorControlBlock *>;

        //
        // Map the APIC base address (same for each processor).
        //
        ApicBase = reinterpret_cast<volatile uint32_t *>(MapIoSpace(0xfee00000,
                                                                    PageSize,
                                                                    MemoryPermissions::ReadWrite,
                                                                    MemoryCache::StrongUncacheable));

        //
        // Copy the AP startup code into the low page.
        //
        auto apCodeSize = reinterpret_cast<uintptr_t>(&StartApEnd) -
                          reinterpret_cast<uintptr_t>(&StartAp16);

        assert(apCodeSize <= PageSize);
        memcpy(StartApCode, &StartAp16, apCodeSize);

        //
        // Apply proper protections to the AP startup code page.
        //
        ProtectPages(StartApCode, PageSize, MemoryPermissions::ReadExecute);

        //
        // Allocate a PCB for the processor and set up initial information.
        //
        StartApData->Pcb = new ProcessorControlBlock(NumProcessors++);
        Processors->push_back(StartApData->Pcb);
        StartApData->Pcb->ApicId = ReadApicRegister(ApicRegister::LocalApicId) >> 24;
        StartApData->Pcb->Tss = &TssBsp;
        asm volatile("mov %%cr3, %0" : "=r"(StartApData->Pcb->PageDirectory));

        //
        // Initialize hyperspace for the BSP.
        //
        InitializeHyperspace(StartApData->Pcb);

        //
        // Copy the page directory (which must be below 4 GB) to the AP startup data.
        //
        assert(StartApData->Pcb->PageDirectory < UINT_MAX);
        StartApData->PageDirectory = static_cast<uint32_t>(StartApData->Pcb->PageDirectory);

        //
        // Set up a temporary GDT that can be accessed from real and protected mode.
        //
        memcpy(StartApData->TempGdt, GdtBsp, sizeof(GdtBsp));
        StartApData->Gdtr.Limit = sizeof(StartApData->TempGdt) - 1;

        //
        // Initialize other startup data.
        //
        StartApData->InitializeProcessor = InitializeProcessor;

        //
        // Perform non-BSP-specific processor initialization.
        //
        InitializeProcessor();
    }

    void InitializeProcessors()
    {
        ObjectRef madtObject;

        try
        {
            madtObject = Object::Open("/System/Devices/Acpi/APIC");
        }
        catch (NotFoundException)
        {
            //
            // This system does not have an MADT.
            //
            return;
        }

        //
        // Initialize processor startup data.
        //

        std::vector<uint8_t> madt(madtObject->GetSize());
        madtObject->Read(&madt[0], madt.size());

        //
        // Initialize a bitmask to represent legacy IRQs that have been hooked up to the IO APIC. IRQ 2
        // is the cascade interrupt and is not to be connected to the IO APIC.
        //
        int legacyIrq = 1 << 2;

        bool bspProcessed = false;
        for (size_t i = sizeof(ACPI_TABLE_MADT); i < madt.size();)
        {
            auto subheader = reinterpret_cast<const ACPI_SUBTABLE_HEADER *>(&madt[i]);
            switch (subheader->Type)
            {
            case ACPI_MADT_TYPE_LOCAL_APIC:
            {
                auto lapic = reinterpret_cast<const ACPI_MADT_LOCAL_APIC *>(&madt[i]);

                if (!bspProcessed)
                {
                    bspProcessed = true;
                    break;
                }

                if (!(lapic->LapicFlags & ACPI_MADT_ENABLED))
                {
                    DbgPrintf("Processor %hhu is disabled", lapic->ProcessorId);
                    break;
                }

                StartProcessor(lapic->Id);
                break;
            }

            case ACPI_MADT_TYPE_IO_APIC:
            {
                auto table = reinterpret_cast<const ACPI_MADT_IO_APIC *>(&madt[i]);

                auto itr = IoApics.begin();
                for (; itr != IoApics.end(); ++itr)
                {
                    if (itr->IrqBase < table->GlobalIrqBase)
                    {
                        break;
                    }
                }

                IoApic ioapic =
                    {
                        .Address = reinterpret_cast<volatile uint32_t *>(MapIoSpace(
                            table->Address,
                            PageSize,
                            MemoryPermissions::ReadWrite,
                            MemoryCache::StrongUncacheable)),

                        .IrqBase = table->GlobalIrqBase};

                IoApics.insert(itr, ioapic);
                break;
            }

            case ACPI_MADT_TYPE_INTERRUPT_OVERRIDE:
            {
                auto intover = reinterpret_cast<const ACPI_MADT_INTERRUPT_OVERRIDE *>(&madt[i]);

                legacyIrq |= 1 << intover->SourceIrq;

                bool activeHigh = true;
                if ((intover->IntiFlags & 3) == 3)
                {
                    activeHigh = false;
                }

                IrqTriggerMode mode = IrqTriggerMode::Edge;
                if ((intover->IntiFlags & 0xc) == 0xc)
                {
                    mode = IrqTriggerMode::Level;
                }

                WriteIoApicIrq(intover->GlobalIrq, activeHigh, mode);
                break;
            }

            default:
                DbgPrintf("Unknown MADT entry %hhu", subheader->Type);
            }

            i += subheader->Length;
        }

        //
        // Program remaining legacy IRQs.
        //
        for (int i = 0; i < 16; ++i)
        {
            if (legacyIrq & (1 << i))
            {
                continue;
            }

            WriteIoApicIrq(i);
        }

        //
        // Tell the ACPI driver to proceed with initialization.
        //
        madtObject->SetAttribute("Device.InitializationComplete");
    }
}
