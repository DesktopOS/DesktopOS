#include <errno.h>
#include <stdlib.h>
#include <locale.h>
#include <string.h>
#include "localedir.h"
#include "closeout.h"
#include "version-etc.h"

#ifndef EXIT_SUCCESS
# define EXIT_SUCCESS 0
#endif

#define HELP_OPTION_DESCRIPTION \
  _("      --help     display this help and exit\n")
#define VERSION_OPTION_DESCRIPTION \
  _("      --version  output version information and exit\n")

#if ! ENABLE_NLS
# undef textdomain
# define textdomain(Domainname) /* empty */
# undef bindtextdomain
# define bindtextdomain(Domainname, Dirname) /* empty */
#endif

#ifndef initialize_main
# define initialize_main(ac, av)
#endif
