/*
 * Stub version of open.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <sys/reent.h>
#include <errno.h>
#include <desktop.h>

extern "C" int _open_r(struct _reent *rptr, char *file, int flags, int mode)
{
	Desktop::Object *handle = Desktop::Open(file);
	if (handle == 0)
	{
		rptr->_errno = ENOENT;
		return -1;
	}
	else
	{
		return (int)handle->GetID();
	}
}
