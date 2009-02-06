/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Process Management
* Desktop Core Component
****************************************/

#ifndef PS_H_131F17E
#define PS_H_131F17E

#include <const.h>
#include <memory.h>
#include <runtime.h>
#include <support/elf.h>
#include <sync.h>
#include <list>
#include <map>
#include <vector>

namespace Kernel
{
	class Mapping;

	enum ExecutableType
	{
		LIBRARY = 0,
		PROGRAM = 1
	};

	enum Priority
	{
		IDLE = 0, VERY_LOW = 2, LOW = 4, LOW_MEDIUM = 6, MEDIUM = 8, MEDIUM_HIGH = 10, HIGH = 12, VERY_HIGH = 14, HIGHEST = 16, CRITICAL_LOWEST = 17, CRITICAL_1 = 18, CRITICAL_2 = 19, CRITICAL_3 = 20, CRITICAL_4 = 21, CRITICAL_5 = 22, CRITICAL_6 = 23, CRITICAL_MEDIUM = 24, CRITICAL_7 = 25, CRITICAL_8 = 26, CRITICAL_9 = 27, CRITICAL_10 = 28, CRITICAL_11 = 29, CRITICAL_12 = 30, CRITICAL_HIGHEST = 31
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

	class MemoryRange
	{
	public:
		MemoryRange(Flags flags, unsigned start, unsigned end, Mapping* map=0);
		Flags flags;
		Mapping* map;
		unsigned start;
		unsigned end;
	};

	class Process : public Object
	{
	public:
		Process(const char* name, int flags=0, const char** args=0, Priority priority = MEDIUM);
		~Process();

		Status Delete();
		int GetArguments(char* arg[]);
		unsigned GetMemoryUsage();
		unsigned GetProcessingTime();
		Process* GetParentProcess();
		unsigned GetPriority();
		void GetProcessName(char*);
		Status GetStatus();
		void GetWorkingDirectory(char* path);
		bool IsSystem();
		void SetPriority(Priority priority);
		Status Terminate();

		char** args;
		ElfInfo elfInfo;
		Object* file;
		std::map<int, File*> handles;
		char* imageContent;
		std::vector<ElfInfo> library;
		Semaphore* memoryLock;
		std::list<MemoryRange*> memoryMap;
		Process* parentProcess;
		TreeIterator* threads;
		unsigned* pageDirectory;
		unsigned* physPagedir;
		std::map<void*,void*,MiVoidCompare> pageTables;
		std::list<Mapping*> mappings;
		Priority priority;
		char* rel;
		unsigned relTotalSize;
		unsigned relEntrySize;
		char* strtab;
		char* sym;
		unsigned time;
		char image[1024];
		char processName[256];
		bool system;
		char currentDir[1024];
		unsigned memoryInUse;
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
	Process* CreateProcess(const std::string& name, int flags=0, const char** args=0, Priority priority=MEDIUM);
	Thread* CreateThread(void(*address)(), int flags=0, Process* ps=0, ThreadPriority priority=THREAD_MEDIUM, void (*userAddress)()=0);
	Timer* CreateTimer(const std::string& name="", int flags=0, CreateObjectMode createMode=CREATE_ONLY, unsigned time=0);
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
	Status LoadLibrary(const char* name, ExecutableType type = LIBRARY);
	void PulseEvent(unsigned);
	void ResumeThread(unsigned handle);
	void* ResolveSymbol(unsigned library, unsigned index);
	void* ResolveSymbolByName(char* name);
	void SetError(Status status);
	void SetEventStatus(unsigned handle, bool status);
	void SetThreadPriority(unsigned handle, ThreadPriority priority);
	void SetPriority(unsigned handle, Priority priority);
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
