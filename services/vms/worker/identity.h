/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a guest's processors say they are
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "state.h"
#include <map>
#include <stdint.h>
#include <utility>

namespace desktop::vms::worker {

// What x86_64's cpuid answers a guest: the host's answers, less the features the kernel does not
// switch for a guest, and with the guest's own processors in place of the host's.
//
// The host is asked once. Its processors can differ, in their caches above all, and a guest's
// processor runs on any of them, so asking each time would tell a guest that its processors change.
class Identity {
public:
  // What one leaf, or one subleaf of it, answers.
  struct Leaf {
    uint32_t eax = 0;
    uint32_t ebx = 0;
    uint32_t ecx = 0;
    uint32_t edx = 0;
    bool operator==(const Leaf &) const = default;
  };

  // What answers depend on of the guest's processor that asks: its number, whether its Linux turned
  // on xsave (CR4.OSXSAVE), and the states it enabled (XCR0).
  struct Asker {
    uint32_t number = 0;
    bool extendedStates = false;
    uint64_t states = 0;
  };

  // `host` is the host's cpuid, and `processors` how many the guest has.
  using Host = Leaf (*)(uint32_t leaf, uint32_t subleaf);
  Identity(Host host, uint32_t processors);

  Leaf answer(uint32_t leaf, uint32_t subleaf, const Asker &asker) const;

  // A number two hosts share only if a guest started on one can go on on the other. It leaves out
  // the answers about caches: no program needs those to be right, and a hybrid host's processors
  // differ in them.
  uint64_t features() const;

  // A saved guest keeps the answers it was started with.
  void save(Saved &saved) const;
  bool load(Loaded &loaded);

private:
  void keepCaches(Host host);

  uint32_t processors_;
  // How many bits of an APIC ID number the processors.
  uint32_t bits_ = 0;

  // The answers that are not made up for each question, by leaf and subleaf. One not here is zero.
  std::map<std::pair<uint32_t, uint32_t>, Leaf> leaves_;
};
} // namespace desktop::vms::worker
