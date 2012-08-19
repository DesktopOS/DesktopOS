/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Process management
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <const.h>
#include <deque>
#include <elf.h>
#include <kernel.h>
#include <object.h>
#include <set>
#include <vector>

#define MAKE_PROCESS_RAII(x) std::shared_ptr<Process>(x, std::mem_fun(&Process::Close))
#define MAKE_THREAD_RAII(x) std::shared_ptr<Thread>(x, std::mem_fun(&Thread::Close))

namespace Kernel
{
    class Process;
    class Timer;
    typedef std::shared_ptr<Process> ProcessRAII;
    typedef std::shared_ptr<Timer> TimerRAII;

    class Loader
    {
        friend class Boot;

    public:
        static void ParseElf(ElfInfo* elfInfo);

    private:
        static char* m_kernelStrtab;
        static ElfSymbol* m_kernelSymtab;
        static size_t m_kernelSymtabSize;
    };

    class Process : public Object
    {
    public:
        Process(const std::string& name,
                int flags,
                std::vector<std::string>& args);
        ~Process();

        struct Counters
        {
            Counters();

            size_t Reserved;
        };

        enum class Counter
        {
            Reserved
        };

        enum class PageDirectoryType
        {
            Physical,
            Virtual
        };

        enum class Priority
        {
            Idle = 0,
            Lowest = 3,
            Low = 6,
            Normal = 9,
            High = 12,
            Highest = 15,
            Critical = 18
        };

        static ProcessRAII Create(const std::string& name,
                                  int flags = 0,
                                  std::vector<std::string> args = std::vector<std::string>());
        Counters GetCounters();
        handle GetId();
        unsigned* GetPageDirectory(PageDirectoryType type = PageDirectoryType::Virtual);
        Priority GetPriority();
        void IncrementCounter(Counter type, size_t value);
        bool IsSystem();
        void SetPriority(Priority priority);

    private:
        void Load(const std::string& path);
        void InitializePageDirectory();

        std::vector<std::string> m_args;
        Counters m_counters;
        static Process* m_currentProcess;
        handle m_id;
        Lock::Token m_counterLock;
        unsigned* m_physicalPageDir;
        Priority m_priority;
        unsigned* m_virtualPageDir;
    };

    class Thread : public Object
    {
        friend class Object;
        friend class Scheduler;

    public:
        Thread(ThreadFunction address, int flags = 0);
        ~Thread();

        enum class Priority
        {
            Idle = -18,
            Lowest = -2,
            Low = -1,
            Normal = 0,
            High = 1,
            Highest = 2,
            Critical = 18
        };

        enum class State
        {
            Ready,
            Running,
            Suspended,
            Terminated,
            Waiting
        };

        static ThreadRAII Create(ThreadFunction address, int flags = 0);
        int GetAbsolutePriority();
        handle GetId();
        Priority GetPriority();
        ProcessRAII GetProcess();
        State GetState();
        void SetPriority(Priority priority);

    private:
        void EndWait(Object* object);
        static void KernelThreadStart();
        void PrepareKernelStack();
        void RemoveFromRunQueue();
        void StartWait(ObjectRAII object);
        void Terminate();
        static void UserThreadStart();

        handle m_id;
        char* m_kernelStackBase;
        char* m_kernelStackPointer;
        Priority m_priority;
        ProcessRAII m_process;
        State m_state;
        ThreadFunction m_threadFunction;
        char* m_userStackBase;
        char* m_userStackPointer;
        std::set<Object*> m_waitObjects;
    };

    class ProcessManager
    {
    public:
        static Process* CurrentProcess;
        static Thread* CurrentThread;
        static Lock::Token GlobalLock;
        static handle NextProcessId;
        static handle NextThreadId;
        static Process* SystemProcess;
    };

    class Scheduler
    {
        friend class Lock;
        friend class Mutex;
        friend class Object;
        friend class Semaphore;
        friend class Thread;

    public:
        static void IdleThread();
        static void Initialize();
        static void Yield();

    private:
        static void IdleLoop();
        static char* ScheduleThread(char* stack);
        static void SwitchProcess();
        static void SwitchThread();
        static char* TimerHandler(char* stack);
        static void WakeThreads(ObjectRAII object, unsigned numThreads = -1);

        static int m_lock;
        static bool m_missedSwitch;
        static int RemainingQuantum;
        static std::deque<Thread*>* RunQueue[19];
        static std::multimap<Object*, Thread*>* Waits;
    };

    class Timer : public Object
    {
    public:
        Timer(int flags);

        static TimerRAII Create(const std::string& name = "",
                                int flags = 0,
                                CreateObjectMode createMode = CreateObjectMode::CreateOnly);

        long long GetRemainingTime();
        void SetTime(long long milliseconds);

    private:

        long long m_time;
    };
}