/* What upstream's configure or CMake build writes from include/ogg/config_types.h.in, written down
   for DesktopOS: the fixed-width types from <stdint.h>. See ../../README.md. */
#ifndef __CONFIG_TYPES_H__
#define __CONFIG_TYPES_H__

#include <inttypes.h>
#include <stdint.h>
#include <sys/types.h>

typedef int16_t ogg_int16_t;
typedef uint16_t ogg_uint16_t;
typedef int32_t ogg_int32_t;
typedef uint32_t ogg_uint32_t;
typedef int64_t ogg_int64_t;
typedef uint64_t ogg_uint64_t;

#endif
