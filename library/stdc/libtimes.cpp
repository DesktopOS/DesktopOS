/*
 * Stub version of times.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <sys/times.h>
#include <errno.h>
#include <sys/reent.h>
#include <desktop.h>

extern "C" clock_t _times_r(struct _reent *rptr, struct tms *buf)
{
	Desktop::Process *p = (Desktop::Process *)Desktop::GetCurrentProcess();
	buf->tms_utime = p->GetProcessingTime();
	buf->tms_stime = 0;
	buf->tms_cutime = 0;
	buf->tms_cstime = 0;
	return buf->tms_utime;
}
