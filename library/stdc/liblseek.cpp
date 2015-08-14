/*
 * Stub version of lseek.
 */

#include <desktop.h>
#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <sys/reent.h>
#include <unistd.h>

extern "C" int _lseek_r(struct _reent *rptr, int file, int ptr, int dir)
{
	Muon::Object obj(file);
	fileoffset ret;
	if (dir == SEEK_SET) {
		ret = obj.Seek(ptr, Muon::SEEK_BEGINNING);
	} else if (dir == SEEK_CUR) {
		ret = obj.Seek(ptr, Muon::SEEK_CURRENT);
	} else {
		ret = obj.Seek(ptr, Muon::SEEK_ENDING);
	}
	
	if (FAILURE(ret)) {
		if (ret == Muon::STATUS_INVALID_HANDLE) {
			rptr->_errno = EBADF;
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
