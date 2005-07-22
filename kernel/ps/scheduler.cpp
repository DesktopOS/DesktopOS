/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Scheduler
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

int psNumTasks, psNextId, psQuantum;
bool psHasFirstTaskRun;
Thread* psCurrentThread;
Process* psCurrentProcess;
extern unsigned psNextHandle;
Queue* psRunQueue[32];
TSS* tss;

unsigned TimerHandler(unsigned stack)
{
	static TreeIterator* timers = new TreeIterator(Ob::Open("/Timers"));
	static TreeIterator* timerTasks = new TreeIterator(Ob::Open("/Processes"));
	static TreeIterator* timerThreads = new TreeIterator(0);
	Thread* thread = 0;
	Process* process = 0;
	Timer* timer;
	Object* wait;

	if (psHasFirstTaskRun)
	{
		psCurrentThread->time++;
		psCurrentProcess->time++;
	}

	timers->Reset();
	while (timer = (Timer*)timers->GetNextChild())
	{
		timer->DecrementTimeRemaining();
		if (timer->GetTimeRemaining() == 0)
		{
			timerTasks->Reset();
			while (process = (Process*)timerTasks->GetNextChild())
			{
				timerThreads->SetParent(process);
				while (thread = (Thread*)timerThreads->GetNextChild())
				{
					if (thread->state == WAIT)
					{
						thread->objectWaits->Reset();
						while (wait = (Object*)thread->objectWaits->CurrentItem())
						{
							if (wait == timer)
							{
								thread->objectWaits->RemoveItem();
								thread->objectWaits->Reset();
								if (!thread->objectWaits->CurrentItem())
								{
									thread->state = SLEEP;
									psRunQueue[thread->GetAbsolutePriority()]->Enqueue(thread);
									break;
								}
							}
							thread->objectWaits->Next();
						}
						thread->objectWaits->Reset();
					}
				}
			}
		}
	}

	if (psHasFirstTaskRun && (psCurrentThread->state == SLEEP || psCurrentThread->state == RUN) && --psQuantum > 0)
		return stack;
	return ScheduleThread(stack);
}

unsigned ScheduleThread(unsigned stack)
{
	Thread* thread;
	if (psHasFirstTaskRun)
		psCurrentThread->kernelStack = stack;
	psHasFirstTaskRun = true;
	psQuantum = 2;
	
	for (int i=31; i>=0; i--)
	{
		if (!psRunQueue[i]->IsEmpty())
		{
			thread = (Thread*)psRunQueue[i]->Dequeue();
			psCurrentThread = thread;
			if (psCurrentProcess && (psCurrentProcess != (Process*)thread->parent))
			{
				psCurrentProcess = (Process*)thread->parent;
				__asm__ __volatile__ ("mov %0,%%cr3": :"r"(psCurrentProcess->physPagedir));
			}
			else
				psCurrentProcess = (Process*)thread->parent;
			thread->state = RUN;
				tss->esp0 = thread->kernelStackTop;
			psRunQueue[i]->Enqueue(thread);
			return thread->kernelStack;
		}
	}
	Panic("System idle thread missing");
}

void Ps::InitializeScheduler()
{
	psHasFirstTaskRun = false;
	psQuantum = 1;
	psCurrentThread = 0;
	psCurrentProcess = 0;
	psNextHandle = 1;
	for (int i=0; i<32; i++)
		psRunQueue[i] = new Queue();
	tss = (TSS*)0xC0111000;
	tss->ss0 = 0x10;
}

void Ps::StartKernelThread()
{
	psCurrentThread->start();
	EndThread();
}

void Ps::StartUserThread()
{
	unsigned char* img = psCurrentProcess->imageContent;
	ElfHeader* elf = (ElfHeader*)img;
	ElfSegment* seg;
	ElfDynamic* dyn;
	if (elf->magic[0] != 0x7F || elf->magic[1] != 'E' || elf->magic[2] != 'L' || elf->magic[3] != 'F')
		EndThread();
	if (elf->bitness != 1 || elf->endian != 1 || elf->ver_1 != 1 || elf->file_type != 2 || elf->machine != 3 || elf->ver_2 != 1)
		EndThread();
	unsigned char* origImg = img;
	img += elf->phtab_offset;

	char buf[32];
	char debug[32];
	unsigned* got;

	psCurrentProcess->rel = 0, psCurrentProcess->sym = 0;

	for (int i = 0; i < elf->num_phs; i++)
	{
		seg = (ElfSegment*)(img + elf->phtab_ent_size * i);
		if (seg->type == 2)			// DYNAMIC
		{
			unsigned offset = seg->offset;
			Queue libs;
			unsigned strOffset = 0;
			GenericItem* lib;
			char loadPath[256];
			while (dyn = (ElfDynamic*)(origImg + offset))
			{
				if (dyn->type == 0) // NULL
					break;
				if (dyn->type == 1)	// NEEDED
					libs.Enqueue(new GenericItem(dyn->ptr));
				if (dyn->type == 2) // PLTRELSZ
					psCurrentProcess->relTotalSize = dyn->ptr;
				if (dyn->type == 3) // PLTGOT
				{
					got = (unsigned*)(dyn->ptr);
					void* urs = Memory::AllocateVirtualMemory(4096);
					Memory::Copy((void*)user_resolve_symbol, urs, 4096);
					*(got+2) = (unsigned)urs;
				}
				if (dyn->type == 5)	// STRTAB
				{
					strOffset = dyn->ptr;
					psCurrentProcess->strtab = (char*)strOffset;
				}
				if (dyn->type == 6) // SYMTAB
					psCurrentProcess->sym = (char*)dyn->ptr;
				if (dyn->type == 23) // JMPREL
					psCurrentProcess->rel = (char*)dyn->ptr;
				offset += 8;
			}
			
			if (!strOffset)
				EndThread();
			while (!libs.IsEmpty())
			{
				lib = (GenericItem*)libs.Dequeue();
				Runtime::CopyString(loadPath, "/FileSystem/Desktop/Library/");
				Runtime::ConcatenateString(loadPath, (char*)(strOffset + lib->value + 3));
				loadPath[Runtime::StringLength(loadPath)-3] = 0;
				if (LoadLibrary(loadPath) != OK)
					EndThread();
			}
		}
		else if(seg->type == 1)		// LOAD
		{
			unsigned char* chr = (unsigned char*)(origImg + seg->offset);
			if (!Memory::AllocateVirtualMemory(seg->mem_size, seg->virt_adr))
				EndThread();
			Memory::Copy((origImg + seg->offset), (void*)seg->virt_adr, seg->disk_size);
		}
	}

	psCurrentThread->stack = (unsigned)Memory::AllocateVirtualMemory(8192) + 8192;
	if (psCurrentThread->stack == 8192)
		EndThread();
	tss->esp0 = psCurrentThread->kernelStack;
	Breakpoint();
	__asm__ __volatile__ ("push $0x23\n"
							"push %0\n"
							"pushf\n"
							"push $0x1B\n"
							"push %1\n"
							"mov $0x23, %%eax\n"
							"mov %%eax, %%ds\n"
							"mov %%eax, %%es\n"
							"mov %%eax, %%fs\n"
							"mov %%eax, %%gs\n"
							"iret\n"
							: :"r"(psCurrentThread->stack),"r"(psCurrentThread->start));
}

int Ps::EndThread()
{
	psCurrentThread->Terminate();
}

Thread* Ps::GetCurrentThread()
{
	return psCurrentThread;
}

Process* Ps::GetCurrentProcess()
{
	return psCurrentProcess;
}

unsigned Ps::GetThreadCount()
{
	return psNumTasks;
}

void Ps::Yield()
{
	psQuantum = 2;
	__asm__ __volatile__ ("int $81");
}

void Ps::RemoveThreadWaitForObject(Object* obj)
{
	TreeIterator* processes = new TreeIterator(Ob::Open("/Processes"));
	TreeIterator* threads = new TreeIterator(0);
	Process* p;
	Thread* t;
	Object* wait;

	while (p = (Process*)processes->GetNextChild())
	{
		threads->SetParent(p);
		while (t = (Thread*)threads->GetNextChild())
		{
			if (t->state == WAIT)
			{
				t->objectWaits->Reset();
				while (wait = (Object*)t->objectWaits->CurrentItem())
				{
					if (wait == obj)
					{
						t->objectWaits->RemoveItem();
						t->objectWaits->Reset();
						if (!t->objectWaits->CurrentItem())
						{
							t->state = SLEEP;
							psRunQueue[t->GetAbsolutePriority()]->Enqueue(t);
						}
						break;
					}
					t->objectWaits->Next();
				}
			}
		}
	}
	delete processes;
	delete threads;
}
