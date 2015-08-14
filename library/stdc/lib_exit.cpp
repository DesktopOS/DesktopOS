/* Stub version of _exit.  */

#include <limits.h>
#include "config.h"
#include <_ansi.h>
#include <_syslist.h>
#include "desktop.h"

extern "C" _VOID
_DEFUN (_exit, (rc),
	int rc)
{
	Muon::GetCurrentProcess()->Terminate();
	while (1);
}
