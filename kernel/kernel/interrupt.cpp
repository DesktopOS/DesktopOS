/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Interrupt support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace Desktop::Kernel
{

    static boost::intrusive::slist<Interrupt> IsrList[16];
    Spinlock IsrListLock[16];
    static_assert(countof(IsrList) == countof(IsrListLock));

    IdtEntry::IdtEntry(enum Type type, InterruptHandler handler, int dpl, int ist)
    {
        memset(this, 0, sizeof(*this));

        if (type == IdtEntry::Type::Interrupt)
        {
            this->type = 0xe;
        }
        else
        {
            this->type = 0xf;
        }

        auto address = reinterpret_cast<uintptr_t>(handler);
        offset = address;
        segment = 8;
        this->dpl = dpl;
        this->ist = ist;
        p = 1;
        offset2 = address >> 16;
        offset3 = address >> 32;
    }

    void InstallInterruptHandler(int irq, IsrFunction isr, void *context)
    {
        if ((irq >= countof(IsrList)) || !isr)
        {
            throw InvalidParameterException();
        }

        auto interrupt = new Interrupt();
        interrupt->Context = context;
        interrupt->Isr = isr;

        Lock::Region lock(IsrListLock[irq]);
        IsrList[irq].push_front(*interrupt);
    }

    void IsrDispatch(TrapFrame *frame, int vector)
    {
        auto irq = vector - Irq0Vector;

        Lock::Region lock(IsrListLock[irq], Lock::Access::Shared);
        for (auto itr = IsrList[irq].cbegin(); itr != IsrList[irq].cend(); ++itr)
        {
            if (itr->Isr(itr->Context))
            {
                DbgPrintf("IRQ %d handled", irq);
                return;
            }
        }

        DbgPrintf("IRQ %d unhandled", irq);
    }
}
