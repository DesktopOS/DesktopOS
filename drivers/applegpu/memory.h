/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An Apple GPU's memory
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "pagetable.h"

#include <base/device.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace desktop::apple_gpu {
class AddressSpace;

// Orders what the processor wrote to memory before what it does next, for the firmware, whose view
// of what the two share is not cached.
inline void sync() { asm volatile("dsb sy" ::: "memory"); }

// What the firmware writes as the driver reads, and the other way around.
template <typename Value> Value load(const Value &from) {
  return __atomic_load_n(&from, __ATOMIC_ACQUIRE);
}
template <typename Value> void store(Value &to, Value value) {
  __atomic_store_n(&to, value, __ATOMIC_RELEASE);
}

// Zeroed memory the GPU can reach, in pages of its size. Nothing that the GPU or its firmware may
// still use is to be destroyed.
class Buffer {
public:
  // Throws for want of memory. A client's is not mapped here, and its own view of it ends with
  // this. The memory is charged to `payer` if there is one.
  enum class Use { kDriver, kClient };
  Buffer(base::DeviceRef device, size_t size, Use use = Use::kDriver,
         const base::Process *payer = nullptr);
  ~Buffer();
  Buffer(const Buffer &) = delete;
  Buffer &operator=(const Buffer &) = delete;

  size_t size() const { return size_; }
  uint8_t *bytes() const { return bytes_; }
  const base::Pageset &pages() const { return pageset_; }

  // Where the page at `offset` is.
  uint64_t place(uint64_t offset) const { return pages_[offset / kPage]; }

private:
  base::DeviceRef device_;
  size_t size_;
  Use use_;
  base::Pageset pageset_;
  std::vector<uint64_t> pages_;
  base::Vmar mapping_;
  uint8_t *bytes_ = nullptr;
};

// The pages of every table.
class Tables final : public TableSource {
public:
  explicit Tables(base::DeviceRef device) : device_(device) {}
  std::optional<TableMemory> take() override;
  void give(const TableMemory &table) override;

private:
  base::DeviceRef device_;
  std::vector<std::unique_ptr<Buffer>> blocks_;
  std::vector<TableMemory> free_;
};

// Ranges of addresses that are free, none of which touch.
class Ranges {
public:
  void add(uint64_t address, uint64_t size);
  std::optional<uint64_t> take(uint64_t size, uint64_t alignment);

private:
  std::map<uint64_t, uint64_t> free_;
};

class Heap;

// A piece of a heap: where the GPU or its firmware finds it and where the driver does. It goes back
// to the heap with this.
class Block {
public:
  Block() = default;
  Block(Heap &heap, uint64_t address, uint8_t *bytes, size_t size)
      : heap_(&heap), address_(address), bytes_(bytes), size_(size) {}
  Block(Block &&other) noexcept { *this = std::move(other); }
  Block &operator=(Block &&other) noexcept;
  ~Block() { reset(); }

  void reset();
  explicit operator bool() const { return heap_; }
  uint64_t address() const { return address_; }
  uint8_t *bytes() const { return bytes_; }
  size_t size() const { return size_; }
  template <typename Type> Type &as(size_t offset = 0) const {
    return *reinterpret_cast<Type *>(bytes_ + offset);
  }

private:
  Heap *heap_ = nullptr;
  uint64_t address_ = 0;
  uint8_t *bytes_ = nullptr;
  size_t size_ = 0;
};

// Small objects in one range of an address space, all with one protection. It takes memory as it
// needs it and keeps it.
//
// Where the firmware caches the range, what it has cached of an object that is freed could still be
// written back over what comes to be in its place, so a freed piece is set aside until the firmware
// has been made to drop its cache: `aside` is how much waits, and `reuse` gives back what had been
// freed when `mark` was called.
class Heap {
public:
  // Everything in it is aligned to `alignment`, and its memory charged to `payer` if there is one.
  Heap(base::DeviceRef device, AddressSpace &space, uint64_t start, uint64_t end,
       Protection protection, size_t step, size_t alignment = kUnit,
       std::shared_ptr<const base::Process> payer = {});
  ~Heap();

  // Zeroed. Throws for want of memory or addresses.
  Block allocate(size_t size, size_t alignment = kUnit);

  size_t aside() const { return asideSize_; }
  size_t mark() const { return aside_.size(); }
  void reuse(size_t marked);

private:
  friend class Block;
  static constexpr size_t kUnit = 0x80;

  struct Chunk {
    uint64_t address = 0;
    std::unique_ptr<Buffer> buffer;
  };

  void free(uint64_t address, size_t size);
  uint8_t *at(uint64_t address) const;

  base::DeviceRef device_;
  AddressSpace &space_;
  uint64_t next_;
  uint64_t end_;
  Protection protection_;
  size_t step_;
  size_t alignment_;
  std::shared_ptr<const base::Process> payer_;
  bool cached_;
  std::vector<Chunk> chunks_;
  Ranges free_;
  std::vector<std::pair<uint64_t, size_t>> aside_;
  size_t asideSize_ = 0;
};
} // namespace desktop::apple_gpu
