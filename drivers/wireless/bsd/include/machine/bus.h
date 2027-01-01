/*
 * bus_space(9) and bus_dma(9). A register window is mapped by the program before the driver
 * attaches, so a space handle is the window's address and every access is a volatile load or store.
 * DMA memory comes from the host's DMA allocator (bsd_host_dma_allocate in host.h), which knows
 * each byte's bus address; loading a map looks the addresses up, and never copies. Memory a device
 * can reach is coherent with the processor on every machine the layer runs on, so syncing is a
 * fence. See drivers/wireless.md, The compatibility layer.
 */
#ifndef _MACHINE_BUS_H_
#define _MACHINE_BUS_H_

#include <sys/types.h>

typedef int bus_space_tag_t;
typedef uintptr_t bus_space_handle_t;

#define BUS_SPACE_BARRIER_READ 0x01
#define BUS_SPACE_BARRIER_WRITE 0x02

/* OpenBSD numbers accesses by bytes: bus_space_read_8 is 64 bits wide. */
#define BSD_BUS_SPACE_ACCESS(bytes, bits)                                                          \
  static inline uint##bits##_t bus_space_read_##bytes(bus_space_tag_t t, bus_space_handle_t h,     \
                                                      bus_size_t o) {                              \
    (void)t;                                                                                       \
    return *(volatile uint##bits##_t *)(h + o);                                                    \
  }                                                                                                \
  static inline void bus_space_write_##bytes(bus_space_tag_t t, bus_space_handle_t h,              \
                                             bus_size_t o, uint##bits##_t v) {                     \
    (void)t;                                                                                       \
    *(volatile uint##bits##_t *)(h + o) = v;                                                       \
  }
BSD_BUS_SPACE_ACCESS(1, 8)
BSD_BUS_SPACE_ACCESS(2, 16)
BSD_BUS_SPACE_ACCESS(4, 32)
BSD_BUS_SPACE_ACCESS(8, 64)
#undef BSD_BUS_SPACE_ACCESS

static inline void bus_space_read_region_1(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o,
                                           uint8_t *into, bus_size_t count) {
  for (bus_size_t i = 0; i < count; ++i) {
    into[i] = bus_space_read_1(t, h, o + i);
  }
}

static inline void bus_space_write_region_1(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o,
                                            const uint8_t *from, bus_size_t count) {
  for (bus_size_t i = 0; i < count; ++i) {
    bus_space_write_1(t, h, o + i, from[i]);
  }
}

static inline int bus_space_subregion(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o,
                                      bus_size_t size, bus_space_handle_t *part) {
  (void)t, (void)size;
  *part = h + o;
  return 0;
}

/* Windows stay mapped for as long as the program has the function. */
static inline void bus_space_unmap(bus_space_tag_t t, bus_space_handle_t h, bus_size_t size) {
  (void)t, (void)h, (void)size;
}

static inline void bus_space_barrier(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o,
                                     bus_size_t l, int flags) {
  (void)t, (void)h, (void)o, (void)l, (void)flags;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

#define BUS_DMA_WAITOK 0x0000
#define BUS_DMA_NOWAIT 0x0001
#define BUS_DMA_ALLOCNOW 0x0002
#define BUS_DMA_COHERENT 0x0004
#define BUS_DMA_STREAMING 0x0008
#define BUS_DMA_BUS1 0x0010
#define BUS_DMA_READ 0x0200
#define BUS_DMA_WRITE 0x0400
#define BUS_DMA_NOCACHE 0x0800
#define BUS_DMA_ZERO 0x1000
#define BUS_DMA_64BIT 0x2000

#define BUS_DMASYNC_PREREAD 0x01
#define BUS_DMASYNC_POSTREAD 0x02
#define BUS_DMASYNC_PREWRITE 0x04
#define BUS_DMASYNC_POSTWRITE 0x08

/* Every driver shares the one allocator, so a tag only names it. */
typedef struct bsd_bus_dma_tag *bus_dma_tag_t;
extern struct bsd_bus_dma_tag bsd_bus_dma_tag;

typedef struct bus_dma_segment {
  bus_addr_t ds_addr;
  bus_size_t ds_len;
  void *_ds_va; /* bus_dmamem_alloc's memory, for bus_dmamem_map */
} bus_dma_segment_t;

struct bus_dmamap {
  bus_size_t _dm_size;
  int _dm_segcnt;
  bus_size_t _dm_maxsegsz;
  bus_size_t _dm_boundary;
  int _dm_flags;

  bus_size_t dm_mapsize;
  int dm_nsegs;
  bus_dma_segment_t dm_segs[1];
};
typedef struct bus_dmamap *bus_dmamap_t;

struct mbuf;
struct proc;

int bus_dmamap_create(bus_dma_tag_t, bus_size_t, int, bus_size_t, bus_size_t, int, bus_dmamap_t *);
void bus_dmamap_destroy(bus_dma_tag_t, bus_dmamap_t);
int bus_dmamap_load(bus_dma_tag_t, bus_dmamap_t, void *, bus_size_t, struct proc *, int);
int bus_dmamap_load_mbuf(bus_dma_tag_t, bus_dmamap_t, struct mbuf *, int);
void bus_dmamap_unload(bus_dma_tag_t, bus_dmamap_t);

static inline void bus_dmamap_sync(bus_dma_tag_t t, bus_dmamap_t map, bus_addr_t offset,
                                   bus_size_t length, int ops) {
  (void)t, (void)map, (void)offset, (void)length, (void)ops;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

int bus_dmamem_alloc(bus_dma_tag_t, bus_size_t, bus_size_t, bus_size_t, bus_dma_segment_t *, int,
                     int *, int);
void bus_dmamem_free(bus_dma_tag_t, bus_dma_segment_t *, int);
int bus_dmamem_map(bus_dma_tag_t, bus_dma_segment_t *, int, size_t, caddr_t *, int);
void bus_dmamem_unmap(bus_dma_tag_t, caddr_t, size_t);

#endif
