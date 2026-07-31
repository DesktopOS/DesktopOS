/*
 * Stub version of read.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <sys/reent.h>
#include <desktop.h>

extern "C" int _read_r(struct _reent *rptr, int file, char *ptr, int len)
{
	Desktop::Object obj(file);
	fileoffset ret = obj.Read(ptr, len);
	if (FAILURE(ret))
	{
		if (ret == Desktop::STATUS_INVALID_HANDLE)
		{
			rptr->_errno = EBADF;
			return -1;
		}
		else if (ret == Desktop::STATUS_NOT_IMPLEMENTED)
		{
			rptr->_errno = ENXIO;
			return -1;
		}
		else
		{
			rptr->_errno = EINVAL;
			return -1;
		}
	}
	else
	{
		return ret;
	}
}
