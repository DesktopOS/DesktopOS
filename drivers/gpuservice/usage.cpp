/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a GPU's rings did, for Gpu.powerSample
 *   Desktop Drivers
 **********************************************************/
#include "usage.h"

#include <algorithm>
#include <iterator>

namespace desktop::gpuservice {
namespace {

// Where each of IdleTimes::lengths ends, in microseconds; the last has no end.
constexpr uint64_t kIdleLengthEnds[RingUse::kIdleLengths - 1] = {100,  500,   1000, 2000,
                                                                 5000, 10000, 20000};

uint64_t microseconds(RingUse::Clock::duration duration) {
  return static_cast<uint64_t>(std::max<int64_t>(
      0, std::chrono::duration_cast<std::chrono::microseconds>(duration).count()));
}

// The entry for `key`, made if there is none, without making a string to look it up.
template <typename Map> typename Map::mapped_type &entry(Map &map, std::string_view key) {
  auto found = map.find(key);
  if (found == map.end()) {
    found = map.emplace(std::string(key), typename Map::mapped_type{}).first;
  }
  return found->second;
}
} // namespace

void RingUse::submitted(std::string_view owner, Clock::time_point now) {
  if (!idleSince_) {
    return;
  }
  auto length = microseconds(now - *idleSince_);
  auto &times = entry(entry(idle_, idleAfter_), owner);
  ++times.count;
  times.microseconds += length;
  auto bucket = static_cast<size_t>(
      std::upper_bound(std::begin(kIdleLengthEnds), std::end(kIdleLengthEnds), length) -
      std::begin(kIdleLengthEnds));
  ++times.lengths[bucket];
  idleSince_.reset();
}

void RingUse::worked(std::string_view owner, uint64_t submissions, Clock::duration held) {
  auto &work = entry(work_, owner);
  work.submissions += submissions;
  work.microseconds += microseconds(held);
}

void RingUse::emptied(std::string_view owner, Clock::time_point now) {
  idleSince_ = now;
  idleAfter_ = owner;
}

std::optional<RingUse::IdleNow> RingUse::idleNow() const {
  if (!idleSince_) {
    return std::nullopt;
  }
  return IdleNow{Clock::now() - *idleSince_, &idleAfter_};
}

void RingUse::sample(::GpuRingSample::Builder into, const char *name, uint32_t pending) const {
  into.setName(name);
  into.setPending(pending);
  if (auto now = idleNow()) {
    into.setIdleNow(microseconds(now->since));
    into.setIdleAfter(now->after->c_str());
  }

  size_t pairs = 0;
  for (const auto &[before, afters] : idle_) {
    pairs += afters.size();
  }
  auto idle = into.initIdle(static_cast<unsigned>(pairs));
  unsigned index = 0;
  for (const auto &[before, afters] : idle_) {
    for (const auto &[after, times] : afters) {
      auto entry = idle[index++];
      entry.setBefore(before.c_str());
      entry.setAfter(after.c_str());
      entry.setCount(times.count);
      entry.setMicroseconds(times.microseconds);
      auto lengths = entry.initLengths(static_cast<unsigned>(times.lengths.size()));
      for (unsigned bucket = 0; bucket < lengths.size(); ++bucket) {
        lengths.set(bucket, times.lengths[bucket]);
      }
    }
  }

  auto work = into.initWork(static_cast<unsigned>(work_.size()));
  index = 0;
  for (const auto &[application, times] : work_) {
    auto entry = work[index++];
    entry.setApplication(application.c_str());
    entry.setSubmissions(times.submissions);
    entry.setMicroseconds(times.microseconds);
  }
}
} // namespace desktop::gpuservice
