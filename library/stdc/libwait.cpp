/*
 * Stub version of wait.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <sys/reent.h>
#include <desktop.h>

extern "C" int _wait_r(struct _reent *rptr, int *status)
{
	rptr->_errno = ECHILD;
	return -1;
}
