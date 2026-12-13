/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's balloon
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include "virtio.h"

namespace desktop::machines::monitor::virtio {

// The balloon (virtio 1.2, 5.5), through which the guest's memory comes back to the host: Linux
// reports blocks of free memory, gives up pages when asked to, and says how it uses its memory.
// Whatever it gives up or reports free is discarded from the guest's memory at once.
//
// The calls below are made under the machine's lock, as the device's registers are.
class Balloon : public Device {
public:
  Balloon(Memory &memory, std::function<void()> raise);

  // What Linux last said of its memory, in bytes. `known` is false until it has said.
  struct Statistics {
    bool known = false;
    uint64_t total = 0;
    uint64_t free = 0;
    uint64_t available = 0;
    uint64_t caches = 0;
  };
  const Statistics &statistics() const { return statistics_; }

  // Asks Linux to say again, which it does a moment later.
  void refresh();

  // Asks Linux to give up `pages` 4 KiB pages, or with zero, to take back any it gave up.
  void target(uint32_t pages);

  // The pages it has given up, and the bytes of free memory it has reported, since it started.
  uint32_t held() const { return held_; }
  uint64_t reported() const { return reported_; }

  bool save(Saved &saved) override;
  bool load(Loaded &loaded) override;

protected:
  void notified(unsigned queue) override;
  void started() override;
  void reset() override;
  uint32_t configuration(uint64_t offset, unsigned size) override;
  void configure(uint64_t offset, unsigned size, uint32_t value) override;

private:
  // Discards the pages a chain of page numbers names, as the inflate queue gives them.
  void inflate(const Chain &chain);
  void report(const Chain &chain);
  void statistics(const Chain &chain);

  // The queues' numbers, which depend on the features the driver accepted: those it did not take
  // have no queue, and the rest close up.
  unsigned statisticsQueue_ = 0;
  unsigned reportingQueue_ = 0;

  // The statistics queue's buffer, kept until more are wanted.
  bool holding_ = false;
  uint16_t holdingHead_ = 0;

  Statistics statistics_;
  uint32_t target_ = 0;
  uint32_t held_ = 0;
  uint64_t reported_ = 0;
};
} // namespace desktop::machines::monitor::virtio
