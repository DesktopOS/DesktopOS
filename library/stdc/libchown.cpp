/*
 * Stub version of chown.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/reent.h>

extern "C" int _chown_r(struct _reent *rptr, const char *path, uid_t owner, gid_t group)
{
	rptr->_errno = EPERM;
	return -1;
}
