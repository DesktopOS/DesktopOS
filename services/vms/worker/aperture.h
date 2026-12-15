/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where Linux maps the GPU's buffers
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <desktop/types.h>
#include <map>
#include <mutex>
#include <stdint.h>

namespace desktop::vms::worker {

// Guest physical addresses past everything else where Linux's programs reach the GPU buffers they
// map: virtio-gpu's host-visible memory. Linux chooses where each goes, and the GPU driver's own
// pages are shown there, cached as that driver says. The GPU device's threads map and unmap, and
// the processors' threads take the faults the guest meets. See services/vms.md#the-gpu.
class Aperture {
public:
  // Only addresses until a buffer is mapped: Linux keeps nothing for each page of it.
  static constexpr uint64_t kSize = uint64_t{64} << 30;

  // `guest` is the guest's physical address space, and [address, address + kSize) the aperture in
  // it.
  Aperture(VmarHandle guest, uint64_t address);
  ~Aperture();
  Aperture(const Aperture &) = delete;
  Aperture &operator=(const Aperture &) = delete;

  // Makes the page shown where a buffer's are not. False if it cannot, and then there is no
  // aperture.
  bool start();

  uint64_t address() const { return address_; }
  bool contains(uint64_t address) const { return address - address_ < kSize; }

  // Shows the first `size` bytes of `pages` from `offset` in the aperture, in place of what was
  // there, and says why if it could not. `turn` is the one clear last gave: a mapping asked for
  // before it is kCanceled.
  SystemCallError map(uint64_t turn, uint64_t offset, uint64_t size, PagesetHandle pages,
                      MemoryCache cache);

  // Shows nothing at [offset, offset + size).
  void unmap(uint64_t turn, uint64_t offset, uint64_t size);

  // Shows nothing anywhere, as the driver starts the device again.
  void clear(uint64_t turn);

  // Takes an access the guest could not make at `address`, which failed with `error`, and says
  // whether the instruction can run again now. A buffer whose driver has gone, or that a saved
  // guest mapped, has no pages, and the guest is given one of the aperture's own in its place.
  // False when there is no memory to show the page with: it can run again later.
  bool fault(uint64_t address, SystemCallError error);

private:
  // Whether [offset, offset + size) is whole pages of the aperture.
  static bool fits(uint64_t offset, uint64_t size);

  SystemCallError show(uint64_t offset, uint64_t size, PagesetHandle pages, MemoryCache cache);

  // Forgets the faults taken in a range, and counts a change to what is shown. Under lock_.
  void changed(uint64_t offset, uint64_t size);

  std::mutex lock_;
  VmarHandle guest_;
  uint64_t address_;
  uint64_t turn_ = 0;
  PagesetHandle scratch_;

  // How often what is shown has changed, and for each page a fault was taken at, the count then.
  // Another processor may have shown the page since the access failed, so only a page that fails
  // again with nothing changed is given the aperture's own.
  uint64_t changes_ = 1;
  std::map<uint64_t, uint64_t> faulted_;
};
} // namespace desktop::vms::worker
