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
#include <memory.h>
#include <runtime.h>
#include <elf.h>
#include <sync.h>
#include <list>
#include <map>
#include <vector>

#define MAKE_PROCESS_RAII(x) std::shared_ptr<Process>(x, std::mem_fun(&Process::Close));
#define MAKE_THREAD_RAII(x) std::shared_ptr<Thread>(x, std::mem_fun(&Thread::Close));
typedef void (*ThreadFunction)();

namespace Kernel
{
    class Mapping;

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

    enum ThreadPriority
    {
        THREAD_IDLE = -31,
        THREAD_LOW = -4,
        THREAD_LOW_MEDIUM = -2,
        THREAD_MEDIUM = 0,
        THREAD_MEDIUM_HIGH = 2,
        THREAD_HIGH = 4
    };

    class Process;
    typedef std::shared_ptr<Process> ProcessRAII;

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

        int GetAbsolutePriority();
        handle GetId();
        Priority GetPriority();
        ProcessRAII GetProcess();
        State GetState();
        void SetPriority(Priority priority);

    private:
        static void KernelThreadStart();
        void PrepareKernelStack();
        void RemoveFromRunQueue();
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
    };

    typedef std::shared_ptr<Thread> ThreadRAII;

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
        friend class Thread;

    public:
        static void IdleThread();
        static void Initialize();
        static void Yield();

    private:
        static char* ScheduleThread(char* stack);
        static void SwitchProcess();
        static void SwitchThread();
        static char* TimerHandler(char* stack);

        static Lock::Token GlobalLock;
        static int RemainingQuantum;
        static std::deque<Thread*>* RunQueue[19];
    };

    class Timer : public Object
    {
    public:
        Timer(const char*, unsigned, bool wait=true);
        Status Create();
        void DecrementTimeRemaining();
        static unsigned GetTimeRemainingFromHandle(unsigned handle);
        unsigned GetTimeRemaining();
        void SetTime(unsigned);
    private:
        unsigned time;
    };

    void AddThreadWaitForObject(Object* obj);
    void CrashProcess(Process*, const char* message, unsigned param=0);

    ProcessRAII CreateProcess(const std::string& name,
                              int flags = 0,
                              std::vector<std::string> args = std::vector<std::string>());

    ThreadRAII CreateThread(ThreadFunction address, int flags = 0);

    Timer* CreateTimer(const std::string& name = "",
                       int flags = 0,
                       CreateObjectMode createMode = CreateObjectMode::CreateOnly,
                       unsigned time = 0);

    int EndThread();
    unsigned GetCurrentProcessHandle();
    Thread* GetCurrentThread();
    unsigned GetAbsoluteThreadPriority(unsigned handle);
    int GetArguments(unsigned handle, char* args[]);
    unsigned GetCurrentThreadHandle();
    unsigned GetParentProcess(unsigned handle);
    bool GetEventStatus(unsigned handle);
    unsigned GetMemoryUsage(unsigned handle);
    unsigned GetThreadPriority(unsigned handle);
    unsigned GetThreadProcessingTime(unsigned handle);
    unsigned GetPriority(unsigned handle);
    unsigned GetProcessingTime(unsigned handle);
    void GetProcessName(unsigned handle, char* name);
    Process* GetSystemProcess();
    void GetWorkingDirectory(unsigned handle, char* path);
    void LoadLibrary(const std::string& name, int flags=0);
    void PulseEvent(unsigned);
    void ResumeThread(unsigned handle);
    void* ResolveSymbol(unsigned library, unsigned index);
    void* ResolveSymbolByName(char* name);
    void SetEventStatus(unsigned handle, bool status);
    void SetThreadPriority(unsigned handle, ThreadPriority priority);
    void Sleep(unsigned);
    void StartKernelThread();
    void StartUserThread();
    void SuspendThread(unsigned handle);
    void TerminateThread(unsigned handle);
    unsigned GetThreadCount();
}