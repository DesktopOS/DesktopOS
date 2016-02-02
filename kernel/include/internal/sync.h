/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Synchronization
*   Muon Kernel Core Component
**********************************************************/
#pragma once

namespace Muon
{
    class Event;
    class Semaphore;
    class Timer;
    typedef std::shared_ptr<Event> EventRAII;
    typedef std::shared_ptr<Semaphore> SemaphoreRAII;
    typedef std::shared_ptr<Timer> TimerRAII;

    class Event : public Object
    {
    public:
        Event(int flags);

        static EventRAII Create(const std::string& name = "",
                                int flags = 0,
                                CreateObjectMode createMode = CreateObjectMode::CreateOnly);
        bool GetStatus();
        void Pulse();
        void SetStatus(bool signalled);

    private:
        ///
        /// \brief Construct a shared pointer to the object.
        ///
        /// \return RAII object representing the object.
        ///
        EventRAII MakeShared();
    };

    class Mutex : public Object
    {
        friend class Lock;

    public:
        enum Flags
        {
            NonReentrant = 0x80000000
        };

        Mutex(int flags);

        static MutexRAII Create(const std::string& name = "",
                                int flags = 0,
                                CreateObjectMode createMode = CreateObjectMode::CreateOnly);
        void Release();
        void Wait() override;

    private:
        ///
        /// \brief Construct a shared pointer to the object.
        ///
        /// \return RAII object representing the object.
        ///
        MutexRAII MakeShared();

        void SetOwner(ThreadRAII thread, int count = 1);
        bool TryWait() override;

        Thread* m_owner;
    };

    class Semaphore : public Object
    {
    public:
        Semaphore(int count, int flags);

        static SemaphoreRAII Create(const std::string& name = "",
                                    int count = 1,
                                    int flags = 0,
                                    CreateObjectMode createMode = CreateObjectMode::CreateOnly);
        void Release();
        void Wait() override;

    private:
        ///
        /// \brief Construct a shared pointer to the object.
        ///
        /// \return RAII object representing the object.
        ///
        SemaphoreRAII MakeShared();

        bool TryWait() override;
    };

    class Timer : public Object
    {
        friend class Scheduler;

    public:
        Timer(long long time, int flags);

        static TimerRAII Create(const std::string& name,
                                long long time,
                                int flags = 0,
                                CreateObjectMode createMode = CreateObjectMode::CreateOnly);

        bool DecrementTime(long long time);

    private:
        ///
        /// Constructs a shared pointer to the object.
        ///
        /// @return RAII object representing the object.
        ///
        TimerRAII MakeShared();

        long long m_initialTime;
        long long m_remainingTime;
    };

    class Sync
    {
    public:
        /**
         * Sleeps for the specified time period.
         *
         * @param time - Period of time to sleep.
         */
        static void Sleep(long long time);
    };
}