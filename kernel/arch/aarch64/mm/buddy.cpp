#include "buddy.h"

#include <common/kprintf.h>
#include <common/ptr.h>
#include <mm/types.h>

namespace desktop::kernel::mm {

namespace {

uint8_t *bitmap;
size_t max_order;
size_t pool_size;

constexpr size_t log2_const(size_t x) {
  size_t res = 0;
  while (x >>= 1) {
    ++res;
  }
  return res;
}

size_t blocks_at(size_t order) { return pool_size >> (order + log2_const(kPageSize)); }

size_t bitmap_offset(size_t order) {
  size_t offset = 0;
  for (size_t i = 0; i < order; ++i) {
    offset += (blocks_at(i) + 7) / 8;
  }
  return offset;
}

size_t get_order(size_t size) { return log2_const(size / kPageSize); }

bool get_bit(size_t order, size_t index) {
  const size_t offset = bitmap_offset(order) + (index >> 3);
  return (bitmap[offset] >> (index & 7)) & 1;
}

void set_bit(size_t order, size_t index) {
  const size_t offset = bitmap_offset(order) + (index >> 3);
  bitmap[offset] |= (1 << (index & 7));
}

void clear_bit(size_t order, size_t index) {
  const size_t offset = bitmap_offset(order) + (index >> 3);
  bitmap[offset] &= ~(1 << (index & 7));
}

bool find_and_split(size_t target_order, size_t *out_index) {
  for (size_t order = target_order; order <= max_order; ++order) {
    size_t num_blocks = blocks_at(order);
    for (size_t i = 0; i < num_blocks; ++i) {
      if (get_bit(order, i)) {
        // Split down
        while (order > target_order) {
          clear_bit(order, i);
          order--;
          i <<= 1;
          set_bit(order, i + 1);
        }
        *out_index = i;
        return true;
      }
    }
  }
  return false;
}

} // namespace

size_t BuddyAllocator::init(size_t size, void *highestVa) {
  const size_t total_blocks = size / kPageSize;
  size_t levels = 0;
  size_t count = total_blocks;

  // Count levels needed (from min block to full span).
  while (count > 1) {
    ++levels;
    count >>= 1;
  }
  // Include the top level.
  ++levels;

  size_t total_bits = 0;
  for (size_t i = 0; i < levels; ++i) {
    total_bits += (total_blocks >> i);
  }

  const ssize_t total_bytes_needed = alignUp((total_bits + 7) / 8, kPageSize); // round up to bytes
  bitmap = reinterpret_cast<uint8_t *>(addPtr(highestVa, -total_bytes_needed));
  pool_size = size;

  kprintf("Buddy alloc bytes needed: %zu, start VA %p", total_bytes_needed, bitmap);

  while ((1 << max_order) < total_blocks) {
    ++max_order;
  }

  // Mark all blocks at all levels as used (clear bits).
  size_t offset = 0;
  for (size_t order = 0; order <= max_order; ++order) {
    size_t bits = blocks_at(order);
    size_t bytes = (bits + 7) / 8;
    for (size_t i = 0; i < bytes; ++i) {
      bitmap[offset + i] = 0;
    }
    offset += bytes;
  }

  return total_bytes_needed;
}

physaddr_t BuddyAllocator::allocate(size_t size) {
  assert(size >= kPageSize);
  assert(isPowerOf2(size));

  auto order = get_order(size);
  size_t index;

  if (!find_and_split(order, &index)) {
    return 0;
  }

  clear_bit(order, index);
  return index << (order + log2_const(kPageSize));
}

void BuddyAllocator::deallocate(physaddr_t address, size_t size) {
  assert(size >= kPageSize);
  assert(isPowerOf2(size));

  auto order = get_order(size);
  size_t offset = reinterpret_cast<size_t>(address);
  size_t index = offset >> (order + log2_const(kPageSize));

  while (order < max_order) {
    size_t buddy = index ^ 1;
    if (!get_bit(order, buddy))
      break;

    clear_bit(order, buddy);
    index >>= 1;
    order++;
  }
  set_bit(order, index);
}

} // namespace desktop::kernel::mm