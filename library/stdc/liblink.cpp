/*
 * Stub version of link.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <desktop.h>
#include <sys/reent.h>

extern "C" int _link_r(struct _reent *rptr, char *existing, char *newpath)
{
	Desktop::Object *file = Desktop::Open(existing);
	if (!file)
	{
		rptr->_errno = ENOENT;
		return -1;
	}
	Desktop::Status ret = file->SetName(newpath);
	if (ret == Desktop::STATUS_INVALID_HANDLE)
	{
		rptr->_errno = ENOENT;
		return -1;
	}
	else if (ret == Desktop::DUPLICATE_NAME)
	{
		rptr->_errno = EEXIST;
		return -1;
	}
	else
	{
		return 0;
	}
}
