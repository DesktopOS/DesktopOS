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
	Desktop::Status ret = obj.Read(ptr, len);
	if (ret == Desktop::INVALID_HANDLE) {
		rptr->_errno = EBADF;
		return -1;
	}
	else if (ret == Desktop::STATUS_NOT_IMPLEMENTED) {
		rptr->_errno = ENXIO;
		return -1;
	}
	else {
		return (obj.GetSize() < len ? obj.GetSize() : len);
	}
}
