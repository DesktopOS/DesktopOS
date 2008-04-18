/*
 * Stub version of open.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include "desktop.h"
#undef errno
extern int errno;
#include "warning.h"

extern "C" int
_DEFUN (_open, (file, flags, mode),
        char *file  _AND
        int   flags _AND
        int   mode)
{
	Desktop::Debug("Open");
	Desktop::Object *handle = Desktop::Open(file);
	if (handle == 0) {
		return -1;
	} else {
		return (int)handle;
	}
}
