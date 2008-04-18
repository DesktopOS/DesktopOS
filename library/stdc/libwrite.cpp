/*
 * Stub version of write.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#undef errno
extern int errno;
#include "desktop.h"

extern "C" int
_DEFUN (_write, (file, ptr, len),
        int   file  _AND
        char *ptr   _AND
        int   len)
{
	Desktop::Debug("Write");
	Desktop::Object obj(file);
	obj.Write(ptr, len);
}

