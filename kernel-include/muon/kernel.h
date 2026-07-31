/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Core kernel support
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <string>
#include <boost/intrusive/set.hpp>
#include <muon/kernelbase.h>
#include <muon/object.h>
#include <muon/types.h>

namespace Desktop::Kernel
{
    class Timer;
    typedef boost::intrusive_ptr<Timer> TimerRef;

    class ExportType Dpc : public boost::intrusive::slist_base_hook<>, private boost::noncopyable
    {
    public:
        typedef void (*DpcFunction)(void *context);
        Export Dpc(DpcFunction function, void *context = nullptr);
        Export bool Queue(int number = -1);

    private:
        static void Handler(TrapFrame *frame);

        void *m_context;
        DpcFunction m_function;
        Spinlock m_lock;
    };

    struct TimerMaxTag;
    struct TimerMinTag;
    typedef boost::intrusive::set_base_hook<boost::intrusive::tag<TimerMaxTag>> TimerMaxHook;
    typedef boost::intrusive::set_base_hook<boost::intrusive::tag<TimerMinTag>> TimerMinHook;

    class ExportType Timer : public Object, public TimerMaxHook, public TimerMinHook
    {
    public:
        enum class Type
        {
            Absolute,
            Relative
        };

        ~Timer();
        Export static TimerRef Create(const std::string &path = "",
                                      CreateFlags flags = CreateFlags::None);

        Export uint64_t GetMaxExpiration() const;
        Export uint64_t GetMinExpiration() const;
        friend void ProcessTimers(void *context);
        void Set(Type type, uint64_t minExpiration, uint64_t maxExpiration = 0);

    private:
        Timer(const std::string &path, InternalFlags flags);

        uint64_t m_creationTime;
        uint64_t m_maxExpiration;
        uint64_t m_minExpiration;
        Type m_type;
    };
}
