/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Object
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ob;

extern Queue* psRunQueue[32];

Object::Object()
{
	id = 0;
	refs = 0;
	name[0] = 0;
	wait = false;
}

Object::Object(char* path)
{
	id = 0;
	refs = 0;
	Runtime::CopyString(name, path);
	type = OBJECT;
	wait = false;
	Ps::SetError(Create());
}

Object* Object::Query(char* path)
{
	return 0;
}

Status Object::Wait()
{
	if (wait)
	{
		Thread* thread = Ps::GetCurrentThread();
		thread->objectWaits->AddItem(this);
		thread->state = Ps::WAIT;
		psRunQueue[thread->GetAbsolutePriority()]->FindAndDequeue(thread);
		Ps::Yield();
	}
	return OK;
}
