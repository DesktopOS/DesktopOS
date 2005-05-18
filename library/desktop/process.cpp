/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Thread object
* Desktop Core Library
****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned param[8];
extern unsigned retval;

Process::Process(unsigned handle)
: Object(handle)
{
}

Process::Process(char* name, bool wait, char* args[], unsigned numArgs)
{
	param[0] = PROCESS;
	param[1] = (unsigned)name;
	param[2] = wait;
	param[3] = (unsigned)args;
	param[4] = numArgs;
	SYSCALL(OB_CREATE);
	handle = retval;
}

Status Process::Terminate()
{
	param[0] = handle;
	SYSCALL(PROCESS_TERMINATE);
	return (Status)retval;
}

Process* Desktop::GetCurrentProcess()
{
	SYSCALL(PS_GETCURRENTPROCESS);
	return new Process(retval);
}

Process* Process::GetParentProcess()
{
	param[0] = handle;
	SYSCALL(PROCESS_GETPARENTPROCESS);
	return new Process(retval);
}

void Process::GetProcessName(char* name)
{
	param[0] = handle;
	param[1] = (unsigned)name;
	SYSCALL(PROCESS_GETPROCESSNAME);
}

void Process::GetWorkingDirectory(char* path)
{
	param[0] = handle;
	param[1] = (unsigned)path;
	SYSCALL(PROCESS_GETWORKINGDIRECTORY);
}
