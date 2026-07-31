/*
 * Stub version of getpid.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <sys/reent.h>
#include <desktop.h>

extern "C" int _getpid_r(struct _reent *rptr)
{
	return Desktop::GetCurrentProcess()->GetID();
}
