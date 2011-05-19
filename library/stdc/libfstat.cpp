/*
 * Stub version of fstat.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <errno.h>
#include <sys/reent.h>

extern "C" int _fstat_r(struct _reent *rptr, int fildes, struct stat *st)
{
	st->st_mode = S_IFCHR;
	return 0;
}
