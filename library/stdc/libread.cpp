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
	Muon::Object obj(file);
	fileoffset ret = obj.Read(ptr, len);
	if (FAILURE(ret)) {
		if (ret == Muon::STATUS_INVALID_HANDLE) {
			rptr->_errno = EBADF;
			return -1;
		}
		else if (ret == Muon::STATUS_NOT_IMPLEMENTED) {
			rptr->_errno = ENXIO;
			return -1;
		}
		else {
			rptr->_errno = EINVAL;
			return -1;
		}
	} else {
		return ret;
	}
}
