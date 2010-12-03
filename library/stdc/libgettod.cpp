/*
 * Stub version of gettimeofday.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <sys/time.h>
#include <sys/times.h>
#include <errno.h>
#include <sys/reent.h>
#include <desktop.h>

struct timeval;

extern "C" int _gettimeofday_r(struct _reent *rptr, struct timeval *ptimeval, void *ptimezone)
{
	Desktop::Time t;
	Desktop::GetCurrentTime(&t);
	
	time_t secs;
	secs = (t.year - 1970) * 31557600;
	secs += (t.month - 1) * 2629800;
	secs += (t.day - 1) * 86400;
	secs += t.hour * 3600;
	secs += t.minute * 60;
	secs += t.second;
	
	suseconds_t usec;
	usec = secs * 1000000;
	ptimeval->tv_sec = secs;
	ptimeval->tv_usec = usec;
	return 0;
}
