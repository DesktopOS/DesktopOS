/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Thread object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Process::Process(unsigned handle)
: Object(handle)
{
	type = PROCESS;
}

Process::Process(const char* name, int flags, char** args, bool wait, Priority priority)
{
	type = PROCESS;
	param[0] = PROCESS;
	param[1] = (unsigned)name;
	param[2] = flags;
	param[3] = (unsigned)args;
	param[4] = wait;
	param[5] = priority;
	SYSCALL(OB_CREATE);
	handle = retval;
}

unsigned Process::GetMemoryUsage()
{
	param[0] = handle;
	SYSCALL(PROCESS_GET_MEMORY_USAGE);
	return retval;
}

unsigned Process::GetPriority()
{
	param[0] = handle;
	SYSCALL(PROCESS_GET_PRIORITY);
	return retval;
}

unsigned Process::GetProcessingTime()
{
	param[0] = handle;
	SYSCALL(PROCESS_GET_PROCESSING_TIME);
	return retval;
}

void Process::SetPriority(Priority priority)
{
	param[0] = handle;
	param[1] = priority;
	SYSCALL(PROCESS_SET_PRIORITY);
}

Status Process::Terminate()
{
	param[0] = handle;
	SYSCALL(PROCESS_TERMINATE);
	return (Status)retval;
}

int Process::GetArguments(char* args[])
{
	param[0] = handle;
	param[1] = (unsigned)args;
	SYSCALL(PROCESS_GET_ARGUMENTS);
	return retval;
}

Process* Desktop::GetCurrentProcess()
{
	SYSCALL(PS_GET_CURRENT_PROCESS);
	return new Process(retval);
}

Process* Process::GetParentProcess()
{
	param[0] = handle;
	SYSCALL(PROCESS_GET_PARENT_PROCESS);
	return new Process(retval);
}

void Process::GetProcessName(char* name)
{
	param[0] = handle;
	param[1] = (unsigned)name;
	SYSCALL(PROCESS_GET_PROCESS_NAME);
}

void Process::GetWorkingDirectory(char* path)
{
	param[0] = handle;
	param[1] = (unsigned)path;
	SYSCALL(PROCESS_GET_WORKING_DIRECTORY);
}
