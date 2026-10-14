#pragma once

#include <bits/nl_item.h>

#ifdef __cplusplus
extern "C" {
#endif

// POSIX message catalogs, which mlibc does not provide. There are no catalogs on this system:
// catopen always fails, so callers fall back to their built-in messages. See
// library/base/mlibc/nl_types.cpp.
typedef void *nl_catd;

#define NL_SETD 1
#define NL_CAT_LOCALE 1

nl_catd catopen(const char *name, int flag);
char *catgets(nl_catd catalog, int set, int message, const char *fallback);
int catclose(nl_catd catalog);

#ifdef __cplusplus
}
#endif
