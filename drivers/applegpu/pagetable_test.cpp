/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple GPU page table test
 *   Desktop Drivers
 **********************************************************/
// The tables an Apple GPU walks, on the build machine.
#include "pagetable.h"

#include <cstdio>
#include <map>
#include <memory>
#include <vector>

namespace desktop::apple_gpu {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

// Tables from a limited supply, found again by where the GPU would find them.
class Supply final : public TableSource {
public:
  explicit Supply(size_t most) : most_(most) {}

  std::optional<TableMemory> take() override {
    if (tables_.size() == most_) {
      return std::nullopt;
    }
    auto address = next_;
    next_ += kPage;
    auto &table = tables_[address];
    table.resize(kPage / sizeof(uint64_t));
    return TableMemory{address, table.data()};
  }
  void give(const TableMemory &table) override { tables_.erase(table.address); }

  size_t used() const { return tables_.size(); }

  // What the GPU finds for an address, by nothing but the tables.
  uint64_t walk(const TableMemory &root, uint64_t address) const {
    auto *table = root.entries;
    for (unsigned shift : {36u, 25u}) {
      auto entry = table[(address >> shift) & ((shift == 36) ? 7 : 2047)];
      if ((entry & 3) != 3) {
        return 0;
      }
      table = const_cast<uint64_t *>(tables_.at(entry & 0x3ffffffc000).data());
    }
    return table[(address >> 14) & 2047];
  }

private:
  size_t most_;
  uint64_t next_ = 0x10000400000;
  std::map<uint64_t, std::vector<uint64_t>> tables_;
};

constexpr uint64_t kPlace = 0x10123400000;
uint64_t place(uint64_t offset) { return kPlace + offset; }

void protections() {
  // Asahi's values for the same.
  check("shared with the firmware", protection::kFirmwareShared.bits == 0x00c0000000000448);
  check("the firmware's own", protection::kFirmware.bits == 0x00c0000000000440);
  check("registers", protection::kRegisters.bits == 0x00c0000000000444);
  check("registers it reads", protection::kRegistersRead.bits == 0x0080000000000444);
  check("the GPU's", protection::kGpu.bits == 0x00c0000000000488);
  check("what it reads", protection::kGpuRead.bits == 0x0080000000000488);
  check("what it writes", protection::kGpuWrite.bits == 0x00a0000000000488);
  check("both's", protection::kBothShared.bits == 0x00e0000000000408);
}

void maps() {
  Supply supply(100);
  auto root = *supply.take();
  {
    PageTable table(supply, root, false);
    check("nothing at first", !table.entry(kPage) && (supply.used() == 1));

    // Over the end of one last table and into the next.
    constexpr uint64_t kAddress = (uint64_t{1} << 25) - 2 * kPage;
    check("mapped", table.map(kAddress, 5 * kPage, place, protection::kGpu));
    auto right = true;
    for (uint64_t i = 0; i < 5; ++i) {
      auto entry = supply.walk(root, kAddress + i * kPage);
      right = right && (entry == (place(i * kPage) | protection::kGpu.bits | 0x803)) &&
              (entry == table.entry(kAddress + i * kPage));
    }
    check("where it was asked to be, for one address space", right);
    check("and nowhere else",
          !supply.walk(root, kAddress - kPage) && !supply.walk(root, kAddress + 5 * kPage));
    check("with the tables it needs", supply.used() == 4);

    table.unmap(kAddress + kPage, 3 * kPage);
    check("the middle taken away",
          supply.walk(root, kAddress) && !supply.walk(root, kAddress + kPage) &&
              !supply.walk(root, kAddress + 3 * kPage) && supply.walk(root, kAddress + 4 * kPage));
    table.unmap(uint64_t{1} << 37, uint64_t{1} << 26);
    check("taking away what was never there makes no tables", supply.used() == 4);

    check("the last page", table.map(kHalf - kPage, kPage, place, protection::kGpuRead) &&
                               supply.walk(root, kHalf - kPage));
  }
  check("tables given back", supply.used() == 1);
}

void shares() {
  // The half every address space has, in which the firmware's own entry is not the driver's.
  Supply supply(100);
  auto root = *supply.take();
  root.entries[0] = 0x1003;
  {
    PageTable table(supply, root, true);
    constexpr uint64_t kUpper = 0xffffffa000000000;
    check("the upper half",
          table.map(kUpper, kPage, place, protection::kFirmware) && (root.entries[2] & 3) == 3 &&
              (supply.walk(root, kUpper) == (kPlace | protection::kFirmware.bits | 3)));
    check("what the firmware has is left to it",
          !table.map(0xffffff8000000000, kPage, place, protection::kFirmware));
  }
  check("and stays", (root.entries[0] == 0x1003) && !root.entries[2]);
}

void runsOut() {
  Supply supply(3);
  auto root = *supply.take();
  PageTable table(supply, root, false);
  check("no memory for a table",
        !table.map((uint64_t{1} << 25) - kPage, 2 * kPage, place, protection::kGpu));
  check("leaves nothing mapped", !table.entry((uint64_t{1} << 25) - kPage));
}
} // namespace
} // namespace desktop::apple_gpu

int main() {
  using namespace desktop::apple_gpu;
  protections();
  maps();
  shares();
  runsOut();
  if (!failures) {
    std::printf("All passed.\n");
  }
  return failures ? 1 : 0;
}
