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
	Muon::Object obj(fildes);
	Muon::Status ret = obj.Close();
	if (ret == Muon::STATUS_INVALID_HANDLE) {
		rptr->_errno = EBADF;
		return -1;
	}
	else {
		return 0;
	}
}
