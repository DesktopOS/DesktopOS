/*
 * Stub version of lseek.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <sys/reent.h>

extern "C" int _lseek_r(struct _reent *rptr, int file, int ptr, int dir)
{
	rptr->_errno = EINVAL;
	return -1;
}
