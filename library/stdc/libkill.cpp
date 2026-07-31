/*
 * Stub version of kill.
 */

#include <desktop.h>
#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <sys/reent.h>
#include <stdio.h>

extern "C" int _kill_r(struct _reent *rptr, int pid, int sig)
{
	char proc[256];
	sprintf(proc, "/System/Processes/%u", pid);
	Desktop::Process *p = (Desktop::Process *)Desktop::Open(proc);
	if (!p)
	{
		rptr->_errno = EINVAL;
		return -1;
	}
	p->Terminate();
	return 0;
}
