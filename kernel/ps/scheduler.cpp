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
									psRunQueue[thread->priority]->Enqueue(thread);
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
			/*if (psCurrentProcess->IsSystem())
				tss->esp0 = thread->kernelStack + 60;
			else*/
				tss->esp0 = thread->kernelStackTop; // + 68;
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
	Object* c = Ob::Open("/Devices/Console");
	unsigned char* img = (unsigned char*)Memory::Allocate(psCurrentProcess->file->GetSize());
	psCurrentProcess->file->Read(img);
	ElfHeader* elf = (ElfHeader*)img;
	ElfSegment* seg;
	if (elf->magic[0] != 0x7F || elf->magic[1] != 'E' || elf->magic[2] != 'L' || elf->magic[3] != 'F')
		EndThread();
	if (elf->bitness != 1 || elf->endian != 1 ||	elf->ver_1 != 1 || elf->file_type != 2 || elf->machine != 3 || elf->ver_2 != 1)
		EndThread();
	img += elf->phtab_offset;
	for (int i = 0; i < elf->num_phs; i++)
	{
		seg = (ElfSegment*)(img + elf->phtab_ent_size * i);
		if (seg->type == 2 || seg->type == 5)
			EndThread();
		else if(seg->type == 1)
		{
			unsigned char* chr = (unsigned char*)seg->virt_adr;
			int pages = (seg->mem_size % 4096 ? 1 : 0) + seg->mem_size / 4096;
			Memory::AllocateVirtualPageAtAddress(seg->virt_adr, pages);
			psCurrentProcess->file->Read((unsigned char*)seg->virt_adr, seg->offset, seg->disk_size);
		}
	}
	psCurrentThread->stack = (unsigned)Memory::AllocateVirtualPage() + 4096;
	tss->esp0 = psCurrentThread->kernelStack;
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
	//ScheduleNext(
	/*psCurrentThread->start();
	EndThread();*/
}

int Ps::EndThread()
{
	psCurrentThread->state = TERMINATE;
	psRunQueue[psCurrentThread->priority]->FindAndDequeue(psCurrentThread);
	Ps::Yield();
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

void Ps::AddThreadWaitForObject(Object* obj)
{
	psCurrentThread->objectWaits->AddItem(obj);
}

/*void Ps::RemoveThreadWaitForObject(Object* obj)
{
	TreeIterator* processes = new TreeIterator(Ob::Open("/Processes"));
	TreeIterator* threads = new TreeIterator(0);
	Process* p;
	Thread* t;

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
					if (wait == timer)
					{
						thread->objectWaits->RemoveItem();
						thread->objectWaits->Reset();
						if (!thread->objectWaits->CurrentItem())
						{
							thread->state = SLEEP;
							psRunQueue[thread->priority]->Enqueue(thread);
							break;
						}
					}
					thread->objectWaits->Next();
					*/
