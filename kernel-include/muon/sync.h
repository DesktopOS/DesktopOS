/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Synchronization support
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <atomic>
#include <boost/core/noncopyable.hpp>
#include <muon/kernel.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    class Lock : private boost::noncopyable
    {
    public:
        enum class Access
        {
            Shared,
            Exclusive
        };

        class Region
        {
        public:
            Region(Lock &lock, Access access = Access::Exclusive);
            ~Region();

        private:
            Lock *m_lock;
        };

        virtual void Acquire(Access access = Access::Exclusive) = 0;
        virtual void Release() = 0;
    };

    class Spinlock : public Lock
    {
    public:
        explicit Spinlock(Irql requiredIrql = Irql::Dispatch);
        virtual void Acquire(Access access = Access::Exclusive);
        virtual void Release();

    private:
        static constexpr uintptr_t m_exclusive = 0x8000000000000000UL;
        Irql m_previousIrql;
        Irql m_requiredIrql;
        std::atomic_uintptr_t m_value;
    };
}
