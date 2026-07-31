/*
 * Stub version of close.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <desktop.h>
#include <sys/reent.h>

extern "C" int _close_r(struct _reent *rptr, int fildes)
{
	Desktop::Object obj(fildes);
	Desktop::Status ret = obj.Close();
	if (ret == Desktop::STATUS_INVALID_HANDLE)
	{
		rptr->_errno = EBADF;
		return -1;
	}
	else
	{
		return 0;
	}
}
