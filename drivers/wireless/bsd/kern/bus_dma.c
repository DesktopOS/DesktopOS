/*
 * bus_dma(9) over the host's DMA allocator. Memory a device reaches comes from that allocator,
 * whether through bus_dmamem_alloc or as mbufs, whose pools allocate from it (pool_get in subr.c),
 * so loading a map only looks bus addresses up; nothing is ever copied through a bounce buffer.
 * Loading memory that did not come from the allocator fails. See drivers/wireless.md.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/mbuf.h>
#include <sys/syslog.h>
#include <machine/bus.h>

#include "host.h"

struct bsd_bus_dma_tag {
  int unused;
};
struct bsd_bus_dma_tag bsd_bus_dma_tag;

int bus_dmamap_create(bus_dma_tag_t tag, bus_size_t size, int segments, bus_size_t maxsegsz,
                      bus_size_t boundary, int flags, bus_dmamap_t *result) {
  (void)tag;
  if (segments < 1 || size == 0) {
    return EINVAL;
  }
  size_t bytes = sizeof(struct bus_dmamap) + (size_t)(segments - 1) * sizeof(bus_dma_segment_t);
  bus_dmamap_t map =
      malloc(bytes, M_DEVBUF, ((flags & BUS_DMA_NOWAIT) ? M_NOWAIT : M_WAITOK) | M_ZERO);
  if (map == NULL) {
    return ENOMEM;
  }
  map->_dm_size = size;
  map->_dm_segcnt = segments;
  map->_dm_maxsegsz = maxsegsz != 0 ? maxsegsz : size;
  map->_dm_boundary = boundary;
  map->_dm_flags = flags;
  *result = map;
  return 0;
}

void bus_dmamap_destroy(bus_dma_tag_t tag, bus_dmamap_t map) {
  (void)tag;
  size_t bytes =
      sizeof(struct bus_dmamap) + (size_t)(map->_dm_segcnt - 1) * sizeof(bus_dma_segment_t);
  free(map, M_DEVBUF, bytes);
}

/*
 * Appends [buffer, buffer + length) to the map's segments, merging with the last where the bus
 * addresses continue it, and splitting at the map's segment size and boundary.
 */
static int load_buffer(bus_dmamap_t map, const void *buffer, bus_size_t length) {
  const char *at = buffer;
  while (length != 0) {
    uint64_t address;
    size_t contiguous = bsd_host_dma_address(at, &address);
    if (contiguous == 0) {
      log(LOG_ERR, "bus_dma: %p is not DMA memory\n", at);
      return EINVAL;
    }
    bus_size_t piece = length < contiguous ? length : contiguous;

    while (piece != 0) {
      bus_size_t take = piece;
      if (map->_dm_boundary != 0) {
        bus_addr_t limit = (address + map->_dm_boundary) & ~(map->_dm_boundary - 1);
        if (take > limit - address) {
          take = limit - address;
        }
      }

      bus_dma_segment_t *last = map->dm_nsegs != 0 ? &map->dm_segs[map->dm_nsegs - 1] : NULL;
      if (last != NULL && last->ds_addr + last->ds_len == address &&
          last->ds_len + take <= map->_dm_maxsegsz &&
          (map->_dm_boundary == 0 ||
           (last->ds_addr & ~(map->_dm_boundary - 1)) == (address & ~(map->_dm_boundary - 1)))) {
        last->ds_len += take;
      } else {
        if (take > map->_dm_maxsegsz) {
          take = map->_dm_maxsegsz;
        }
        if (map->dm_nsegs == map->_dm_segcnt) {
          return EFBIG;
        }
        map->dm_segs[map->dm_nsegs].ds_addr = address;
        map->dm_segs[map->dm_nsegs].ds_len = take;
        map->dm_segs[map->dm_nsegs]._ds_va = (void *)at;
        ++map->dm_nsegs;
      }

      address += take;
      at += take;
      piece -= take;
      length -= take;
    }
  }
  return 0;
}

int bus_dmamap_load(bus_dma_tag_t tag, bus_dmamap_t map, void *buffer, bus_size_t length,
                    struct proc *p, int flags) {
  (void)tag, (void)p, (void)flags;
  map->dm_nsegs = 0;
  map->dm_mapsize = 0;
  if (length > map->_dm_size) {
    return EINVAL;
  }
  int error = load_buffer(map, buffer, length);
  if (error != 0) {
    map->dm_nsegs = 0;
    return error;
  }
  map->dm_mapsize = length;
  return 0;
}

int bus_dmamap_load_mbuf(bus_dma_tag_t tag, bus_dmamap_t map, struct mbuf *m, int flags) {
  (void)tag, (void)flags;
  map->dm_nsegs = 0;
  map->dm_mapsize = 0;
  if ((bus_size_t)m->m_pkthdr.len > map->_dm_size) {
    return EINVAL;
  }
  for (; m != NULL; m = m->m_next) {
    if (m->m_len == 0) {
      continue;
    }
    int error = load_buffer(map, mtod(m, void *), (bus_size_t)m->m_len);
    if (error != 0) {
      map->dm_nsegs = 0;
      map->dm_mapsize = 0;
      return error;
    }
    map->dm_mapsize += (bus_size_t)m->m_len;
  }
  return 0;
}

void bus_dmamap_unload(bus_dma_tag_t tag, bus_dmamap_t map) {
  (void)tag;
  map->dm_nsegs = 0;
  map->dm_mapsize = 0;
}

/* One contiguous allocation, however many segments the caller allows. */
int bus_dmamem_alloc(bus_dma_tag_t tag, bus_size_t size, bus_size_t alignment, bus_size_t boundary,
                     bus_dma_segment_t *segments, int count, int *used, int flags) {
  (void)tag;
  if (count < 1 || size == 0 || (alignment & (alignment - 1)) != 0 || alignment > PAGE_SIZE) {
    return EINVAL;
  }
  if (boundary != 0 && size > boundary) {
    return EINVAL;
  }
  uint64_t address;
  /* Page-aligned memory never crosses a boundary of at least its own size it is smaller than. */
  size_t aligned = boundary != 0 ? PAGE_SIZE : (alignment != 0 ? alignment : 1);
  void *memory = bsd_host_dma_allocate(size, aligned, &address);
  if (memory == NULL) {
    return ENOMEM;
  }
  if (boundary != 0 && (address & ~(boundary - 1)) != ((address + size - 1) & ~(boundary - 1))) {
    bsd_host_dma_free(memory, size);
    return ENOMEM;
  }
  (void)flags; /* the allocator always zeroes, as BUS_DMA_ZERO asks */
  segments[0].ds_addr = address;
  segments[0].ds_len = size;
  segments[0]._ds_va = memory;
  *used = 1;
  return 0;
}

void bus_dmamem_free(bus_dma_tag_t tag, bus_dma_segment_t *segments, int count) {
  (void)tag;
  for (int i = 0; i < count; ++i) {
    bsd_host_dma_free(segments[i]._ds_va, segments[i].ds_len);
  }
}

int bus_dmamem_map(bus_dma_tag_t tag, bus_dma_segment_t *segments, int count, size_t size,
                   caddr_t *mapped, int flags) {
  (void)tag, (void)size, (void)flags;
  if (count != 1) {
    return EINVAL;
  }
  *mapped = segments[0]._ds_va;
  return 0;
}

void bus_dmamem_unmap(bus_dma_tag_t tag, caddr_t mapped, size_t size) {
  (void)tag, (void)mapped, (void)size;
}
