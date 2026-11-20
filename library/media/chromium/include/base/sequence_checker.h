// Chromium's checks that a class is used from one sequence, which compile to nothing here.
#pragma once

#define SEQUENCE_CHECKER(name) static_assert(true)
#define DCHECK_CALLED_ON_VALID_SEQUENCE(name, ...) static_assert(true)
#define DETACH_FROM_SEQUENCE(name) static_assert(true)
#define VALID_CONTEXT_REQUIRED(name)
#define GUARDED_BY_CONTEXT(name)
