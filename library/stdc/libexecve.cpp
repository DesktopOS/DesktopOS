/*
 * Stub version of execve.
 */

#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include <errno.h>
#include <sys/reent.h>

extern "C" int _execve_r(struct _reent *rptr, char *name, char **argv, char **env)
{
	rptr->_errno = EACCES;
	return -1;
}
