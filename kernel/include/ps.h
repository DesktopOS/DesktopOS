/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Process Management
* Desktop Core Component
****************************************/

#ifndef PS_H_131F17E
#define PS_H_131F17E

#include <rtl.h>
#include <ob.h>
#include <mm.h>
#include <list>

extern "C" void user_resolve_symbol();
extern "C" unsigned TimerHandler(unsigned);
extern "C" unsigned ScheduleThread(unsigned);

namespace Kernel
{
	namespace Ps
	{
		enum State
		{
			TERMINATE, SLEEP, WAIT, RUN, SUSPEND
		};

		enum ExecutableType
		{
			LIBRARY = 0,
			PROGRAM = 1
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

		enum Priority
		{
			IDLE = 0, VERY_LOW = 2, LOW = 4, LOW_MEDIUM = 6, MEDIUM = 8, MEDIUM_HIGH = 10, HIGH = 12, VERY_HIGH = 14, HIGHEST = 16, CRITICAL_LOWEST = 17, CRITICAL_1 = 18, CRITICAL_2 = 19, CRITICAL_3 = 20, CRITICAL_4 = 21, CRITICAL_5 = 22, CRITICAL_6 = 23, CRITICAL_MEDIUM = 24, CRITICAL_7 = 25, CRITICAL_8 = 26, CRITICAL_9 = 27, CRITICAL_10 = 28, CRITICAL_11 = 29, CRITICAL_12 = 30, CRITICAL_HIGHEST = 31
		};

		typedef struct
		{
			unsigned type;
			unsigned ptr;
		} ElfDynamic;

		typedef struct
		{
			unsigned char magic[4];
			unsigned char bitness;
			unsigned char endian;
			unsigned char ver_1;
			unsigned char res[9];
			unsigned short file_type;
			unsigned short machine;
			unsigned ver_2;
			void (*entry)();
			unsigned phtab_offset;
			unsigned shtab_offset;
			unsigned flags;
			unsigned short file_hdr_size;
			unsigned short phtab_ent_size;
			unsigned short num_phs;
			unsigned short shtab_ent_size;
			unsigned short num_shs;
			unsigned short shstrtab_index;
		} ElfHeader;

		class ElfInfo
		{
		public:
			ElfInfo();
			ElfInfo(unsigned num);
			bool operator==(const char* rhs);
			bool operator==(const ElfInfo*& rei);

			unsigned base;
			unsigned* got;
			char* jumpRelocation;
			std::list<ElfInfo*> library;
			char* name;
			unsigned number;
			unsigned pltRelocationSize;
			char* relocation;
			unsigned relocationSize;
			void* resolve;
			char* string;
			char* symbol;
		};

		typedef struct
		{
			unsigned offset;
			unsigned info;
		} ElfRelocation;

		typedef struct
		{
			unsigned name;
			unsigned type;
			unsigned flags;
			unsigned addr;
			unsigned offset;
			unsigned size;
			unsigned link;
			unsigned info;
			unsigned addralign;
			unsigned entsize;
		} ElfSection;

		typedef struct
		{
			unsigned type;
			unsigned offset;
			unsigned virt_adr;
			unsigned phys_adr;
			unsigned disk_size;
			unsigned mem_size;
			unsigned flags;
			unsigned align;
		} ElfSegment;

		typedef struct
		{
			unsigned name;
			unsigned value;
			unsigned size;
			unsigned char info;
			unsigned char other;
			unsigned short index;
		} ElfSymbol;

		typedef struct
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
		} TSS;
	}

	class ObjectHandle
	{
	public:
		ObjectHandle(Object*);
		bool operator==(const unsigned& rhs);

		std::list<Attribute*>::iterator aIterator;
		ObjectIterator* iterator;
		Object* object;
		unsigned handle;
	};

	class PTE
	{
	public:
		PTE(void* virtualAddr, void* physicalAddr);
		bool operator==(const void* rhs);
		void* virtualAddress;
		void* physicalAddress;
	};

	class Process : public Object
	{
	public:
		Process(const char* name, char** args=0, bool wait=false, Ps::Priority priority = Ps::MEDIUM);
		~Process();

		Status Create();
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
		void SetPriority(Ps::Priority priority);
		Status Terminate();

		char** args;
		Ps::ElfInfo* elfInfo;
		Object* file;
		std::list<ObjectHandle*> handles;
		char* imageContent;
		std::list<MemoryRange*> memoryMap;
		Process* parentProcess;
		TreeIterator* threads;
		unsigned* pageDirectory;
		unsigned* physPagedir;
		std::list<PTE*> pageTables;
		Ps::Priority priority;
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

	class Event : public Object
	{
	public:
		Event(const char* name, bool wait = false, bool status = 0);
		
		bool GetStatus();
		void Pulse();
		void SetStatus(bool status);

		bool status;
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

	class Thread : public Object
	{
	public:
		Thread(void(*address)(), Process* ps=0, bool wait=false, Ps::ThreadPriority priority = Ps::THREAD_MEDIUM, void (*userAddress)() = 0);
		~Thread();

		Status Create();
		Status Delete();
		unsigned GetAbsolutePriority();
		unsigned GetPriority();
		unsigned GetProcessingTime();
		void SetPriority(Ps::ThreadPriority priority);
		Status Suspend();
		Status Resume();
		void Terminate();

		Status error;
		unsigned kernelStack;
		unsigned kernelStackTop;
		unsigned stack;
		void (*start)();
		Ps::ThreadPriority priority;
		Ps::State state;
		std::list<Object*> objectWaits;
		unsigned time;
		void (*userAddress)();
		bool waitAll;
		Object* timeout;
		Object* waited;
	};

	namespace Ps
	{
		extern "C"
		{
			int EndThread();
			Process* GetCurrentProcess();
			unsigned GetCurrentProcessHandle();
			Thread* GetCurrentThread();
			unsigned GetAbsoluteThreadPriority(unsigned handle);
			int GetArguments(unsigned handle, char* args[]);
			unsigned GetParentProcess(unsigned handle);
			Status GetError();
			bool GetEventStatus(unsigned handle);
			unsigned GetMemoryUsage(unsigned handle);
			unsigned GetThreadPriority(unsigned handle);
			unsigned GetThreadProcessingTime(unsigned handle);
			unsigned GetPriority(unsigned handle);
			unsigned GetProcessingTime(unsigned handle);
			void GetProcessName(unsigned handle, char* name);
			void GetWorkingDirectory(unsigned handle, char* path);
			Status LoadLibrary(char* name, ExecutableType type = LIBRARY);
			void PulseEvent(unsigned);
			void ResumeThread(unsigned handle);
			void* ResolveSymbol(unsigned library, unsigned index);
			void SetError(Status status);
			void SetEventStatus(unsigned handle, bool status);
			void SetThreadPriority(unsigned handle, Ps::ThreadPriority priority);
			void SetPriority(unsigned handle, Ps::Priority priority);
			void StartKernelThread();
			void StartUserThread();
			void SuspendThread(unsigned handle);
			Status TerminateProcess(unsigned handle);
			void TerminateThread(unsigned handle);
			unsigned GetThreadCount();
			void InitializeScheduler();
			void Yield();
			void Sleep(unsigned);
			void Crash(Process*, char*, unsigned param=0);
			unsigned GetCurrentThreadHandle();
		}
	}

	extern "C"
	{
		void PsAddThreadWaitForObject(Object* obj);
		void* PsResolveSymbolByName(char* name);
	}
}

#endif
