/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Core kernel support (base layer)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstdint>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <muon/types.h>


namespace Muon::Kernel
{
    enum class Irql : uint64_t
    {
        Normal = 0,
        Dispatch = 2,
        Timer = 0xd,
        Ipi = 0xe,
        High = 0xf
    };


    struct NvContext
    {
        uint64_t Rbx;
        uint64_t Rbp;
        uint64_t R12;
        uint64_t R13;
        uint64_t R14;
        uint64_t R15;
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
        union
        {
            uint64_t ErrorCode;
            uint64_t PreviousIrql;
        };
        uint64_t Rip;
        uint64_t Cs;
        uint64_t Rflags;
        uint64_t Rsp;
        uint64_t Ss;
    } Packed(8);


    class ExportType Dpc : public boost::intrusive::slist_base_hook<>, private boost::noncopyable
    {
    public:
        typedef void (*DpcFunction)(void *context);
        Export Dpc(DpcFunction function, void *context = nullptr);
        Export void Queue(int number = -1);

    private:
        static void Handler(TrapFrame *frame);

        void *m_context;
        DpcFunction m_function;
    };


    Export uint64_t GetMonotonicTicks();
    Export void Panic(const char *message, TrapFrame *frame = nullptr) NoReturn;
    Export void Sleep(uint64_t minTime, uint64_t maxTime = 0);
    Export void Stall(uint64_t microseconds);
}
