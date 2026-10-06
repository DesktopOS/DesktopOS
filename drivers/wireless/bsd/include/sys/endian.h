/*
 * OpenBSD's byte swapping names over the compiler's builtins.
 */
#ifndef _SYS_ENDIAN_H_
#define _SYS_ENDIAN_H_

#include <sys/types.h>

#define swap16(x) __builtin_bswap16(x)
#define swap32(x) __builtin_bswap32(x)
#define swap64(x) __builtin_bswap64(x)

#define htole16(x) ((__uint16_t)(x))
#define htole32(x) ((__uint32_t)(x))
#define htole64(x) ((__uint64_t)(x))
#define letoh16(x) ((__uint16_t)(x))
#define letoh32(x) ((__uint32_t)(x))
#define letoh64(x) ((__uint64_t)(x))
#define le16toh(x) letoh16(x)
#define le32toh(x) letoh32(x)
#define le64toh(x) letoh64(x)
#define htobe16(x) swap16((__uint16_t)(x))
#define htobe32(x) swap32((__uint32_t)(x))
#define htobe64(x) swap64((__uint64_t)(x))
#define betoh16(x) swap16((__uint16_t)(x))
#define betoh32(x) swap32((__uint32_t)(x))
#define betoh64(x) swap64((__uint64_t)(x))
#define be16toh(x) betoh16(x)
#define be32toh(x) betoh32(x)
#define be64toh(x) betoh64(x)

#define htons(x) htobe16(x)
#define ntohs(x) betoh16(x)
#define htonl(x) htobe32(x)
#define ntohl(x) betoh32(x)

static inline __uint16_t bemtoh16(const void *p) {
  const __uint8_t *b = (const __uint8_t *)p;
  return (__uint16_t)((b[0] << 8) | b[1]);
}
static inline __uint32_t bemtoh32(const void *p) {
  const __uint8_t *b = (const __uint8_t *)p;
  return ((__uint32_t)b[0] << 24) | ((__uint32_t)b[1] << 16) | ((__uint32_t)b[2] << 8) | b[3];
}
static inline __uint16_t lemtoh16(const void *p) {
  const __uint8_t *b = (const __uint8_t *)p;
  return (__uint16_t)(b[0] | (b[1] << 8));
}
static inline __uint32_t lemtoh32(const void *p) {
  const __uint8_t *b = (const __uint8_t *)p;
  return b[0] | ((__uint32_t)b[1] << 8) | ((__uint32_t)b[2] << 16) | ((__uint32_t)b[3] << 24);
}
static inline void htobem16(void *p, __uint16_t v) {
  __uint8_t *b = (__uint8_t *)p;
  b[0] = (__uint8_t)(v >> 8);
  b[1] = (__uint8_t)v;
}
static inline void htobem32(void *p, __uint32_t v) {
  __uint8_t *b = (__uint8_t *)p;
  b[0] = (__uint8_t)(v >> 24);
  b[1] = (__uint8_t)(v >> 16);
  b[2] = (__uint8_t)(v >> 8);
  b[3] = (__uint8_t)v;
}
static inline void htolem16(void *p, __uint16_t v) {
  __uint8_t *b = (__uint8_t *)p;
  b[0] = (__uint8_t)v;
  b[1] = (__uint8_t)(v >> 8);
}
static inline void htolem32(void *p, __uint32_t v) {
  __uint8_t *b = (__uint8_t *)p;
  b[0] = (__uint8_t)v;
  b[1] = (__uint8_t)(v >> 8);
  b[2] = (__uint8_t)(v >> 16);
  b[3] = (__uint8_t)(v >> 24);
}

#endif
