/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Process Management
* Desktop Core Component
****************************************/

#ifndef PS_H_131F17E
#define PS_H_131F17E

#include <const.h>
#include <memory.h>
#include <runtime.h>
#include <elf.h>
#include <sync.h>
#include <list>
#include <map>
#include <vector>

#define MAKE_PROCESS_RAII(x) std::shared_ptr<Process>(x, std::mem_fun(&Process::Close));

namespace Kernel
{
	class Mapping;

	enum ExecutableType
	{
		LIBRARY = 0,
		PROGRAM = 1
	};

	enum LoaderFlags
	{
		LOADER_DELAYED_RESOLVE = 1,
		LOADER_IMMEDIATE_RESOLVE = 2
	};

	enum State
	{
		TERMINATE, SLEEP, THREAD_WAIT, RUN, SUSPEND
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

	struct TSS
	{
		unsigned short backlink, __blh;
		unsigned esp0;
		unsigned short ss0, __ss0h;
		unsigned esp1;
		unsigned short ss1, __ss1h;
		unsigned esp2;
		unsigned short ss2, __ss2h;
		unsigned cr3;
		unsigned eip;
		unsigned eflags;
		unsigned eax, ecx, edx, ebx;
		unsigned esp, ebp, esi, edi;
		unsigned short es, __esh;
		unsigned short cs, __csh;
		unsigned short ss, __ssh;
		unsigned short ds, __dsh;
		unsigned short fs, __fsh;
		unsigned short gs, __gsh;
		unsigned short ldt, __ldth;
		unsigned short trace, bitmap;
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

            bytes Reserved;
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

        Counters GetCounters();
        unsigned GetId();
        unsigned* GetPageDirectory(PageDirectoryType type = PageDirectoryType::Virtual);
        void IncrementCounter(Counter type, bytes value);
        bool IsSystem();

    private:
        void Load(const std::string& path);

        std::vector<std::string> m_args;
        Counters m_counters;
        unsigned m_id;
        Lock::Token m_counterLock;
        unsigned* m_physicalPageDir;
        ProcessPriority::Enum m_priority;
        unsigned* m_virtualPageDir;
	};

    typedef std::shared_ptr<Process> ProcessRAII;

    class ProcessManager
	{
	public:
        static Lock::Token GlobalLock;
        static handle NextId;
        static unsigned* SystemPageDir;
        static Process* SystemProcess;
    };

	class Thread : public Object
	{
	public:
		Thread(void(*address)(), Process* ps=0, int flags = 0, ThreadPriority priority = THREAD_MEDIUM, void (*userAddress)() = 0);
		~Thread();

		Status Delete();
		unsigned GetAbsolutePriority();
		unsigned GetPriority();
		unsigned GetProcessingTime();
		void SetPriority(ThreadPriority priority);
		Status Suspend();
		Status Resume();
		void Terminate();

		Status error;
		unsigned kernelStack;
		unsigned kernelStackTop;
		unsigned stack;
		void (*start)();
		ThreadPriority priority;
		State state;
		std::list<Object*> objectWaits;
		unsigned time;
		void (*userAddress)();
		bool waitAll;
		Object* timeout;
		Object* waited;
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

	Thread* CreateThread(void(*address)(), int flags=0, Process* ps=0, ThreadPriority priority=THREAD_MEDIUM, void (*userAddress)()=0);

	Timer* CreateTimer(const std::string& name = "",
                       int flags = 0,
                       CreateObjectMode::Enum createMode = CreateObjectMode::CreateOnly,
                       unsigned time = 0);

	int EndThread();
	Process* GetCurrentProcess();
	unsigned GetCurrentProcessHandle();
	Thread* GetCurrentThread();
	unsigned GetAbsoluteThreadPriority(unsigned handle);
	int GetArguments(unsigned handle, char* args[]);
	unsigned GetCurrentThreadHandle();
	unsigned GetParentProcess(unsigned handle);
	Status GetError();
	bool GetEventStatus(unsigned handle);
	unsigned GetMemoryUsage(unsigned handle);
	unsigned GetThreadPriority(unsigned handle);
	unsigned GetThreadProcessingTime(unsigned handle);
	unsigned GetPriority(unsigned handle);
	unsigned GetProcessingTime(unsigned handle);
	void GetProcessName(unsigned handle, char* name);
	Process* GetSystemProcess();
	void GetWorkingDirectory(unsigned handle, char* path);
	void InitializeScheduler();
	void LoadLibrary(const std::string& name, int flags=0);
	void PulseEvent(unsigned);
	void ResumeThread(unsigned handle);
	void* ResolveSymbol(unsigned library, unsigned index);
	void* ResolveSymbolByName(char* name);
	void SetError(Status status);
	void SetEventStatus(unsigned handle, bool status);
	void SetThreadPriority(unsigned handle, ThreadPriority priority);
	void SetPriority(unsigned handle, ProcessPriority::Enum priority);
	void Sleep(unsigned);
	void StartKernelThread();
	void StartUserThread();
	void SuspendThread(unsigned handle);
	Status TerminateProcess(unsigned handle);
	void TerminateThread(unsigned handle);
	unsigned GetThreadCount();
	void Yield();

	extern "C"
	{
		void user_resolve_symbol();
		unsigned TimerHandler(unsigned);
		unsigned ScheduleThread(unsigned);
	}
}

#endif
