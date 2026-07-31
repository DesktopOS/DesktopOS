/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace Desktop::Kernel
{

    void AlignmentCheckHandler(TrapFrame *frame)
    {
        Panic("Alignment check exception", frame);
    }

    void BoundRangeExceededHandler(TrapFrame *frame)
    {
        Panic("Bound range exceeded exception", frame);
    }

    void BreakpointHandler(TrapFrame *frame)
    {
        Panic("Breakpoint exception", frame);
    }

    void DebugHandler(TrapFrame *frame)
    {
        Panic("Debug exception", frame);
    }

    void DeviceNotAvailableHandler(TrapFrame *frame)
    {
        Panic("Device not available exception", frame);
    }

    void DivideErrorHandler(TrapFrame *frame)
    {
        Panic("Divide error exception", frame);
    }

    void DoubleFaultHandler(TrapFrame *frame)
    {
        Panic("Double fault exception", frame);
    }

    void GeneralProtectionHandler(TrapFrame *frame)
    {
        Panic("General protection exception", frame);
    }

    void InvalidOpcodeHandler(TrapFrame *frame)
    {
        Panic("Invalid opcode exception", frame);
    }

    void InvalidTssHandler(TrapFrame *frame)
    {
        Panic("Invalid TSS exception", frame);
    }

    void MachineCheckHandler(TrapFrame *frame)
    {
        Panic("Machine check exception", frame);
    }

    void NmiHandler(TrapFrame *frame)
    {
        if (PanicInProgress)
        {
            for (;;)
            {
                asm("hlt");
            }
        }

        Panic("Non-maskable interrupt", frame);
    }

    void OverflowHandler(TrapFrame *frame)
    {
        Panic("Overflow exception", frame);
    }

    void SegmentNotPresentHandler(TrapFrame *frame)
    {
        Panic("Segment not present", frame);
    }

    void SimdFloatingPointExceptionHandler(TrapFrame *frame)
    {
        Panic("SIMD floating point exception", frame);
    }

    void StackFaultHandler(TrapFrame *frame)
    {
        Panic("Stack fault exception", frame);
    }

    void TerminateHandler()
    {
        static int tried_throw = 0;
        try
        {
            if (!tried_throw++)
            {
                throw;
            }
        }
        catch (const std::exception &e)
        {
            Panic(e.what());
        }

        Panic("An unexpected exception has occurred");
    }

    void UnexpectedTrapHandler(TrapFrame *frame)
    {
        Panic("Unexpected trap", frame);
    }

    void VirtualizationExceptionHandler(TrapFrame *frame)
    {
        Panic("Virtualization exception", frame);
    }

    void X87FpuFloatingPointErrorHandler(TrapFrame *frame)
    {
        Panic("X87 FPU floating point error", frame);
    }
}
