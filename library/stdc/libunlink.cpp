/*
 * Stub version of unlink.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <sys/reent.h>
#include <desktop.h>

extern "C" int _unlink_r(struct _reent *rptr, char *name)
{
	Desktop::Status ret = Desktop::Delete(name);
	if (ret == Desktop::STATUS_NOT_FOUND)
	{
		rptr->_errno = ENOENT;
		return -1;
	}
	else if (ret == Desktop::DIRECTORY_NOT_EMPTY)
	{
		rptr->_errno = EBUSY;
		return -1;
	}
	else
	{
		return 0;
	}
}
