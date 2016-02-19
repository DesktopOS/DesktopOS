/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Core kernel support (internal)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdint>
#include <boost/core/noncopyable.hpp>
#include <muon/types.h>

namespace Muon::Kernel
{
    struct ProcessorControlBlock
    {
        unsigned Number;
        void *CurrentThread;
    };


    enum class Irql : uint64_t
    {
        Normal = 0,
        Dispatch = 2,
        Timer = 0xd,
        Ipi = 0xe,
        High = 0xf
    };


    class RaisedIrql : private boost::noncopyable
    {
    public:
        RaisedIrql(Irql irql);
        ~RaisedIrql();

    private:
        Irql previous;
    };


    struct TrapFrame
    {
        uint64_t Rax;
        uint64_t Rcx;
        uint64_t Rdx;
        uint64_t Rsi;
        uint64_t Rdi;
        uint64_t R8;
        uint64_t R9;
        uint64_t R10;
        uint64_t R11;
        uint64_t Unused;
        uint128_t Xmm0;
        uint128_t Xmm1;
        uint128_t Xmm2;
        uint128_t Xmm3;
        uint128_t Xmm4;
        uint128_t Xmm5;
        uint128_t Xmm6;
        uint128_t Xmm7;
        uint128_t Xmm8;
        uint128_t Xmm9;
        uint128_t Xmm10;
        uint128_t Xmm11;
        uint128_t Xmm12;
        uint128_t Xmm13;
        uint128_t Xmm14;
        uint128_t Xmm15;
        uint64_t ErrorCode;
        uint64_t Rip;
        uint64_t Cs;
        uint64_t Rflags;
        uint64_t Rsp;
        uint64_t Ss;
    } Packed(8);


    class DisabledInterruptsRegion : private boost::noncopyable
    {
    public:
        DisabledInterruptsRegion();
        ~DisabledInterruptsRegion();

    private:
        bool enabled;
    };


    bool DisableInterrupts();
    void EnableInterrupts();
    ProcessorControlBlock *GetCurrentPcb();
    void Panic(const char *message, TrapFrame *frame = nullptr) NoReturn;


    extern uintptr_t InitialStack[0x400];
}
