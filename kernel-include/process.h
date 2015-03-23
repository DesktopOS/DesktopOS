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
#include <list>
#include <object.h>
#include <set>
#include <sync.h>
#include <vector>

namespace Kernel
{
    struct ElfInfo;
    struct ElfSymbol;
    class Process;
    class Timer;
    typedef std::shared_ptr<Process> ProcessRAII;
    typedef std::shared_ptr<Timer> TimerRAII;

    class Loader
    {
        friend class Boot;
        friend struct ElfInfo;

    public:
        ///
        /// \brief Parse an executable and perform dynamic linking.
        ///
        /// Fills in elfInfo with information about the module, performs validation, and performs
        /// dynamic linking.
        ///
        /// \param elfInfo  : Information about the ELF module.
        ///
        /// \throw InvalidFormatException       : The ELF module failed validation.
        /// \throw NotImplementedException      : The requested module type is not a driver.
        /// \throw UnresolvedSymbolException    : A required symbol could not be resolved.
        ///
        static void ParseElf(ElfInfo& elfInfo);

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
        volatile unsigned* GetPageDirectory(PageDirectoryType type = PageDirectoryType::Virtual);
        Priority GetPriority();
        void IncrementCounter(Counter type, size_t value);
        bool IsSystem();
        void SetPriority(Priority priority);

    private:
        void Load(const std::string& path);
        void InitializePageDirectory();

        ///
        /// \brief Construct a shared pointer to the object.
        ///
        /// \return RAII object representing the object.
        ///
        ProcessRAII MakeShared();

        std::vector<std::string> m_args;
        Counters m_counters;
        static Process* m_currentProcess;
        handle m_id;
        Lock::Standard m_counterLock;
        volatile unsigned* m_physicalPageDir;
        Priority m_priority;
        volatile unsigned* m_virtualPageDir;
    };

    class Thread : public Object
    {
        friend class Object;
        friend class Scheduler;

    public:
        Thread(ThreadFunction address, int flags, void* context);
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

        ///
        /// \brief Construct a shared pointer to the object.
        ///
        /// \return RAII object representing the object.
        ///
        ThreadRAII MakeShared();

        static ThreadRAII Create(ThreadFunction address, int flags = 0, void* context = nullptr);
        int GetAbsolutePriority();
        handle GetId();
        Priority GetPriority();
        ProcessRAII GetProcess();
        State GetState();
        void SetPriority(Priority priority);

    private:
        int EndWait(Object* object);
        static void KernelThreadStart();

        ///
        /// \brief Initialize the kernel stack for the current thread.
        ///
        /// Sets up stack structures that will be popped while returning from the timer
        /// or yield interrupts and transfers control to the appropriate start
        /// function.
        ///
        void PrepareKernelStack();
        void RemoveFromRunQueue();
        void StartWait(ObjectRAII object);
        void Terminate();

        ///
        /// \brief Initial function for user-mode threads.
        ///
        /// Sets up stack structures that will place the thread into ring 3 and
        /// transfer control to the thread function upon invoking iret.
        ///
        /// \throw NotImplementedException  : Always thrown.
        ///
        static void UserThreadStart();

        void* m_context;
        handle m_id;
        char* m_kernelStackBase;
        char* m_kernelStackPointer;
        Priority m_priority;
        ProcessRAII m_process;
        int m_queuedPriority;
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
        static Lock::Standard GlobalLock;
        static std::atomic<handle> NextProcessId;
        static std::atomic<handle> NextThreadId;
        static Process* SystemProcess;
    };

    class Scheduler
    {
        friend class Event;
        friend class Mutex;
        friend class Object;
        friend class Semaphore;
        friend class Thread;
        friend class Timer;

    public:
        static void IdleThread(void* context);
        static void Initialize();
        static void Yield();

    private:
        static void IdleLoop();
        static char* ScheduleThread(char* stack);
        static void SwitchProcess();
        static void SwitchThread();
        static char* TimerHandler(char* stack);
        static void WakeThreads(ObjectRAII object, unsigned numThreads = -1);

        static const int EndWaitBoost = 2;
        static const int MaxPriority = 19;

        static std::list<Timer*>* m_timers;
        static int m_remainingQuantum;
        static std::deque<Thread*>* m_runQueue[MaxPriority];
        static std::multimap<Object*, Thread*>* m_waits;
    };
}