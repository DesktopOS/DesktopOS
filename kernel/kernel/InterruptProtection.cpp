/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   InterruptProtection class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace Desktop::Kernel
{

    void InterruptProtection::Lower(Irql irql)
    {
        Irql previous;

        asm volatile("mov %%cr8, %0" : "=r"(previous));
        if (irql > previous)
        {
            Panic("Attempt to lower to an elevated interrupt protection level");
        }

        asm volatile("mov %0, %%cr8" ::"r"(irql));
    }

    Irql InterruptProtection::Raise(Irql irql)
    {
        Irql previous;

        asm volatile("mov %%cr8, %0" : "=r"(previous));
        if (irql < previous)
        {
            Panic("Attempt to raise to a lower interrupt protection level");
        }

        asm volatile("mov %0, %%cr8" ::"r"(irql));
        return previous;
    }

    InterruptProtection::Region::Region(Irql irql)
    {
        previous = Raise(irql);
    }

    InterruptProtection::Region::~Region()
    {
        Lower();
    }

    void InterruptProtection::Region::Lower()
    {
        InterruptProtection::Lower(previous);
    }
}
