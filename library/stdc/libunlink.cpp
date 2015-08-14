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
	Muon::Status ret = Muon::Delete(name);
	if (ret == Muon::STATUS_NOT_FOUND) {
		rptr->_errno = ENOENT;
		return -1;
	}
	else if (ret == Muon::DIRECTORY_NOT_EMPTY) {
		rptr->_errno = EBUSY;
		return -1;
	}
	else {
		return 0;
	}
}
