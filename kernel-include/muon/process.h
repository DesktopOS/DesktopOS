/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <muon/object.h>

namespace Desktop::Kernel
{
    class Process;
    class Thread;
    struct WaitBlock;

    typedef boost::intrusive_ptr<Process> ProcessRef;
    typedef int (*ThreadFunction)(void *context);
    typedef boost::intrusive_ptr<Thread> ThreadRef;

    class Process : public Object
    {
    public:
        enum class PageDirectoryType : int_fast8_t
        {
            Physical,
            Virtual
        };

        enum class Priority : int_fast8_t
        {
            Idle = 0,
            Low = 2,
            Normal = 4,
            High = 6,
            Critical = 8
        };

        ~Process();
        static ProcessRef Create(const std::string &name,
                                 std::vector<std::string> args = std::vector<std::string>());

        handle GetId();
        volatile unsigned *GetPageDirectory(PageDirectoryType type = PageDirectoryType::Virtual);
        Priority GetPriority();
        bool IsSystem();
        void SetPriority(Priority priority);

    private:
        Process(unsigned id, const std::string &path, std::vector<std::string> &args);
        void Load(const std::string &path);
        void InitializePageDirectory();

        std::vector<std::string> m_args;
        unsigned m_id;
        Priority m_priority;
    };

    class ExportType Thread : public Object
    {
    public:
        enum class Priority
        {
            Idle = -8,
            Low = -3,
            Normal = 0,
            High = 3,
            Critical = 8
        };

        enum State
        {
            WaitCommitted = 0, // Referenced in asm
            Waiting = 1,       // Referenced in asm
            Creating,
            Ready,
            Running,
            Suspended,
            Terminated,
            WaitAborted,
            WaitProcessing,
        };

        Export ~Thread();
        Export static ThreadRef Create(ThreadFunction address, void *context = nullptr);
        Export static ThreadRef Current();
        Export uint_fast8_t GetAbsolutePriority();
        Export unsigned GetId();
        Export Priority GetPriority();
        Export ProcessRef GetProcess();
        Export State GetState();
        Export void SetPriority(Priority priority);
        Export void Start();

        friend void asmoffsets();
        friend void Sleep(uint64_t minTime, uint64_t maxTime);
        friend class Object;

    private:
        Thread(unsigned id, ThreadFunction address, void *context);
        void AddToRunQueue();
        void PrepareKernelStack();
        int ProcessWaitBlocks(bool aborted);
        static void SelectThread();
        void Terminate();
        void TerminateSelf();

        std::list<WaitBlockRef> m_awaiting;
        void *m_context;
        ThreadFunction m_function;
        unsigned m_id;
        uintptr_t *m_kernelStackBase;
        uintptr_t *m_kernelStackPointer;
        static constexpr unsigned m_kernelStackPages = 4;
        std::shared_ptr<NvContext> m_nvContext;
        Priority m_priority;
        ProcessRef m_process;
        int m_queuedPriority;
        int m_returnCode;
        TimerRef m_timer;
        void *m_userStackBase;
        void *m_userStackPointer;
        std::atomic<uint32_t> m_state;
        bool m_terminate;
    };
}
