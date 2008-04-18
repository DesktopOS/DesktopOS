/*
 * Stub version of getpid.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#undef errno
extern int errno;
#include <desktop.h>

extern "C" int _getpid()
{
	return Desktop::GetCurrentProcess()->GetID();
}
