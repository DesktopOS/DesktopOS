// The C library has no fts. With HAVE_FTS 0, config.h declares upstream's replacement, which
// compats.c defines, so this is it. strmode.c includes extern.h, which names FTSENT, without
// including config.h first.
#pragma once
#include "config.h"
