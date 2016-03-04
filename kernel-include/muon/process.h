/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Process manager
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <muon/object.h>

namespace Muon::Kernel
{
    class Process;
    class Thread;

    typedef std::shared_ptr<Process> ProcessRef;
    typedef int (*ThreadFunction)(void *context);
    typedef std::shared_ptr<Thread> ThreadRef;

    class Process : public Object
    {
    public:
        enum class PageDirectoryType
        {
            Physical,
            Virtual
        };

        enum class Priority
        {
            Idle = 0,
            Low = 2,
            Normal = 4,
            High = 6,
            Critical = 8
        };

        ~Process();
        static ProcessRef Create(const std::string& name,
                                 unsigned flags = 0,
                                 std::vector<std::string> args = std::vector<std::string>());

        handle GetId();
        volatile unsigned *GetPageDirectory(PageDirectoryType type = PageDirectoryType::Virtual);
        Priority GetPriority();
        bool IsSystem();
        void SetPriority(Priority priority);

    private:
        Process(unsigned id, const std::string &name, unsigned flags, std::vector<std::string> &args);
        void Load(const std::string &path);
        void InitializePageDirectory();
        ProcessRef MakeShared();

        std::vector<std::string> m_args;
        unsigned m_id;
        Priority m_priority;
    };

    class Thread : public Object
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

        enum class State
        {
            Creating,
            Ready,
            Running,
            Suspended,
            Terminated,
            Waiting
        };

        ~Thread();
        static ThreadRef Create(ThreadFunction address, unsigned flags = 0, void *context = nullptr);
        int GetAbsolutePriority();
        unsigned GetId();
        Priority GetPriority();
        ProcessRef GetProcess();
        State GetState();
        void SetPriority(Priority priority);
        void Start();

        friend void asmoffsets();

    private:
        Thread(unsigned id, ThreadFunction address, unsigned flags, void *context);
        void AddToRunQueue();
        int EndWait(Object *object);
        ThreadRef MakeShared();
        void PrepareKernelStack();
        void RemoveFromRunQueue();
        static void SelectThread();
        void StartWait(ObjectRef object);
        void Terminate();

        void *m_context;
        ThreadFunction m_function;
        unsigned m_id;
        uintptr_t *m_kernelStackBase;
        uintptr_t *m_kernelStackPointer;
        static constexpr unsigned m_kernelStackPages = 3;
        std::shared_ptr<NvContext> m_nvContext;
        Priority m_priority;
        ProcessRef m_process;
        int m_queuedPriority;
        int m_returnCode;
        State m_state;
        void *m_userStackBase;
        void *m_userStackPointer;
        std::set<Object *> m_waitObjects;
    };
}
