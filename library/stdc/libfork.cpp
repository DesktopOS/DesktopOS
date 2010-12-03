/*
 * Stub version of fork.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <sys/reent.h>

extern "C" int _fork_r(struct _reent *rptr)
{
	rptr->_errno = EAGAIN;
	return -1;
}
