/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Devicetree
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include <arch/gic.h>

namespace desktop::kernel::boot {
namespace {
constexpr uint32_t kFdtMagic = 0xd00dfeed;

// Sanity bounds on the header's own totalsize, used to reject a chance run of four bytes that
// happen to read as the magic.
//
// The upper bound is deliberately well clear of what is expected rather than snug against it. QEMU
// pads the virt board's tree out to a full megabyte and declares that padded figure as totalsize,
// so the "few tens of kilobytes" a devicetree actually needs is not the number this sees.
constexpr uint32_t kMinimumSize = sizeof(FdtHeader);
constexpr uint32_t kMaximumSize = 0x200000;

// Everything in a flattened devicetree is big-endian, whatever the machine is.
uint32_t readBigEndian(uint32_t value) { return __builtin_bswap32(value); }

// The five tokens the structure block is made of.
constexpr uint32_t kTokenBeginNode = 1;
constexpr uint32_t kTokenEndNode = 2;
constexpr uint32_t kTokenProperty = 3;
constexpr uint32_t kTokenNop = 4;
constexpr uint32_t kTokenEnd = 9;

// A property value is a run of 32-bit big-endian cells, and how many of them make up an address or
// a length is whatever the parent node's #address-cells and #size-cells say. Read a cell at a time
// rather than as a 64-bit quantity: the value is only guaranteed to be four-byte aligned, and the
// cell count can be one.
uint64_t readCells(const uint32_t *&cells, uint32_t count) {
  uint64_t value = 0;
  for (uint32_t i = 0; i < count; ++i) {
    value = (value << 32) | readBigEndian(*cells++);
  }

  return value;
}

// Walks the structure block, calling visit() for every property with the depth of the node holding
// it (the root is depth 1), that node's name, the property's name, and its value. Nodes are
// reported to enter() and leave() so a caller can accumulate across one node's properties, which is
// what reading a memory node takes: whether it is one is a property, and so is its address range,
// and the two arrive in whichever order the writer chose.
template <class Enter, class Visit, class Leave>
void walk(const FdtHeader *fdt, Enter &&enter, Visit &&visit, Leave &&leave) {
  auto base = reinterpret_cast<const uint8_t *>(fdt);
  auto structure = reinterpret_cast<const uint32_t *>(base + readBigEndian(fdt->structureOffset));
  auto end = structure + readBigEndian(fdt->structureSize) / sizeof(uint32_t);
  auto strings = reinterpret_cast<const char *>(base + readBigEndian(fdt->stringsOffset));

  const char *node = "";
  unsigned depth = 0;

  while (structure < end) {
    switch (readBigEndian(*structure++)) {
    case kTokenBeginNode: {
      node = reinterpret_cast<const char *>(structure);

      // The name is NUL terminated and then padded out to the next four byte boundary.
      structure += (strlen(node) + 4) / sizeof(uint32_t);
      enter(++depth, node);
      break;
    }

    case kTokenEndNode:
      leave(depth--, node);
      break;

    case kTokenProperty: {
      auto length = readBigEndian(structure[0]);
      auto name = strings + readBigEndian(structure[1]);
      auto value = structure + 2;
      structure = value + (length + 3) / sizeof(uint32_t);
      visit(depth, node, name, value, length);
      break;
    }

    case kTokenNop:
      break;

    case kTokenEnd:
    default:
      return;
    }
  }
}

const FdtHeader *validate(physaddr_t physical) {
  if (physical < kRamBase || physical >= kRamBase + kLargePageSize) {
    return nullptr;
  }

  auto header = static_cast<const FdtHeader *>(physicalToBootVirtual(physical));
  if (readBigEndian(header->magic) != kFdtMagic) {
    return nullptr;
  }

  auto size = readBigEndian(header->totalSize);
  if ((size < kMinimumSize) || (size > kMaximumSize)) {
    return nullptr;
  }

  return header;
}
} // namespace

// QEMU builds a devicetree for the virt board and places it in memory whatever kind of image it was
// given, but it only hands the address over when it booted through the Linux arm64 protocol. Given
// an ELF it takes the bare-metal path instead: it enters at e_entry with the registers cleared, so
// x0 is zero rather than the devicetree pointer the architecture's boot protocol would have put
// there.
//
// So x0 is used when it holds something, and otherwise the blob is looked for where QEMU leaves it,
// which is the base of RAM -- below the kernel, which is why the linker script does not load at
// 0x40000000. Both paths are validated the same way rather than trusted, because "the firmware
// probably put it here" is not a thing to build a memory map on.
const FdtHeader *findDevicetree(uintptr_t fromRegister) {
  if (auto header = validate(fromRegister)) {
    DbgPrintf("Devicetree at %p, %u bytes (from x0)", fromRegister,
              readBigEndian(header->totalSize));
    return header;
  }

  for (physaddr_t candidate = kRamBase; candidate < kRamBase + physaddr_t{kPageSize} * 16;
       candidate += kPageSize) {
    if (auto header = validate(candidate)) {
      DbgPrintf("Devicetree at %p, %u bytes (found below the kernel; x0 held %p)", candidate,
                readBigEndian(header->totalSize), fromRegister);
      return header;
    }
  }

  return nullptr;
}
// The /memory nodes. A node is one when its device_type says so, which is what the specification
// makes the test rather than the memory@address name it conventionally carries -- and since the two
// properties that matter can arrive in either order, the reg value is remembered as the node is
// read and decoded when the node closes.
//
// #address-cells and #size-cells come from the root, whose properties the specification requires to
// precede its subnodes, so one pass is enough. The defaults are what the specification names for a
// node that does not say.
size_t devicetreeMemory(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity) {
  uint32_t addressCells = 2;
  uint32_t sizeCells = 1;

  const uint32_t *reg = nullptr;
  uint32_t regLength = 0;
  bool isMemory = false;
  size_t found = 0;

  walk(
      fdt,
      [&](unsigned depth, const char *) {
        if (depth == 2) {
          reg = nullptr;
          regLength = 0;
          isMemory = false;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if (depth == 1) {
          if (!strcmp(name, "#address-cells")) {
            addressCells = readBigEndian(*value);
          } else if (!strcmp(name, "#size-cells")) {
            sizeCells = readBigEndian(*value);
          }
        } else if (depth == 2) {
          if (!strcmp(name, "device_type")) {
            isMemory = length && !strcmp(reinterpret_cast<const char *>(value), "memory");
          } else if (!strcmp(name, "reg")) {
            reg = value;
            regLength = length;
          }
        }
      },
      [&](unsigned depth, const char *) {
        if ((depth != 2) || !isMemory || !reg) {
          return;
        }

        // One reg value can describe several banks, as an address and a length repeated.
        auto stride = addressCells + sizeCells;
        auto cellCount = regLength / sizeof(uint32_t);
        for (uint32_t offset = 0; offset + stride <= cellCount; offset += stride) {
          auto cells = reg + offset;
          auto start = readCells(cells, addressCells);
          auto size = readCells(cells, sizeCells);

          if (found < capacity) {
            ranges[found] = {start, size};
          }

          ++found;
        }
      });

  return found;
}

// The processors, from /cpus. A cpu node's reg is the affinity in MPIDR_EL1, which is what a PSCI
// call names a processor by and what the interrupt controller routes to -- so it is the identifier
// everything about a secondary core is asked for.
//
// Matched on device_type rather than on the cpu@N name, for the reason the memory nodes are: the
// specification makes the property the test. That also keeps the /cpus/cpu-map subtree out of the
// answer, which describes the same processors again as a socket and cluster hierarchy and whose
// nodes have no device_type at all.
//
// The cell count comes from /cpus rather than from the root, #address-cells being a property of the
// node whose children are being addressed. Two is the specification's default for a node that does
// not say; this board says one.
size_t devicetreeProcessors(const FdtHeader *fdt, uint64_t *affinities, size_t capacity) {
  uint32_t addressCells = 2;

  const uint32_t *reg = nullptr;
  bool isProcessor = false;
  bool inProcessors = false;
  size_t found = 0;

  walk(
      fdt,
      [&](unsigned depth, const char *node) {
        if (depth == 2) {
          inProcessors = !strcmp(node, "cpus");
        } else if (depth == 3) {
          reg = nullptr;
          isProcessor = false;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if ((depth == 2) && inProcessors) {
          if (!strcmp(name, "#address-cells")) {
            addressCells = readBigEndian(*value);
          }
        } else if ((depth == 3) && inProcessors) {
          if (!strcmp(name, "device_type")) {
            isProcessor = length && !strcmp(reinterpret_cast<const char *>(value), "cpu");
          } else if (!strcmp(name, "reg")) {
            reg = value;
          }
        }
      },
      [&](unsigned depth, const char *) {
        if ((depth != 3) || !inProcessors || !isProcessor || !reg) {
          return;
        }

        auto cells = reg;
        if (found < capacity) {
          affinities[found] = readCells(cells, addressCells);
        }

        ++found;
      });

  return found;
}

// How to reach the firmware that turns a processor on, and what to ask it.
//
// Both are read rather than assumed. The conduit is whichever instruction traps to whatever
// implements PSCI -- hvc when it is the hypervisor level above this kernel, smc when it is the
// secure world -- and getting it wrong is an exception rather than a refusal. The function
// identifier is spelled out by the binding as well, so there is nothing to look up: a board using
// the 32-bit calling convention names a different number here and this asks for the one it names.
bool devicetreePsci(const FdtHeader *fdt, bool &hypervisorCall, uint32_t &cpuOn) {
  bool found = false;
  bool inPsci = false;

  walk(
      fdt,
      [&](unsigned depth, const char *node) { inPsci = (depth == 2) && !strcmp(node, "psci"); },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if ((depth != 2) || !inPsci) {
          return;
        }

        if (!strcmp(name, "method")) {
          hypervisorCall = length && !strcmp(reinterpret_cast<const char *>(value), "hvc");
          found = true;
        } else if (!strcmp(name, "cpu_on")) {
          cpuOn = readBigEndian(*value);
        }
      },
      [&](unsigned, const char *) {});

  return found;
}

// The ramdisk, from /chosen. This board's boot archive is what QEMU was given with -initrd, and the
// two properties below are where it says it put it -- the same pair the arm64 Linux boot protocol
// uses, written into the tree whether or not the pointer to that tree was ever handed over.
//
// The values are read as one cell or two rather than as a 64-bit quantity. The Linux binding does
// not fix the width, and writers disagree: QEMU writes two cells on this board, but firmware that
// writes one is common enough that assuming eight bytes is a standard early bug -- it reads the
// high half of a one-cell value as the whole of a two-cell one and lands nowhere.
//
// Returns false when there is no ramdisk, which is not an error here: a kernel with no boot archive
// is one that boots to its own idle thread, and saying so is better than panicking on a machine
// somebody meant to start without one.
bool devicetreeInitrd(const FdtHeader *fdt, MemoryRange *range) {
  uint64_t start = 0;
  uint64_t end = 0;

  walk(
      fdt, [](unsigned, const char *) {},
      [&](unsigned depth, const char *node, const char *name, const uint32_t *value,
          uint32_t length) {
        if ((depth != 2) || strcmp(node, "chosen") != 0 || ((length != 4) && (length != 8))) {
          return;
        }

        auto cells = value;
        auto address = readCells(cells, length / sizeof(uint32_t));

        if (!strcmp(name, "linux,initrd-start")) {
          start = address;
        } else if (!strcmp(name, "linux,initrd-end")) {
          end = address;
        }
      },
      [](unsigned, const char *) {});

  if (!start || (end <= start)) {
    return false;
  }

  *range = {start, end - start};
  return true;
}

// The memory reservation block, which is a list of address and length pairs terminated by a pair of
// zeroes. It sits outside the structure block and predates it, so it is read directly.
//
// Honoured rather than assumed empty: QEMU's virt board reserves nothing, but the same code is what
// a board whose firmware keeps memory for itself will need, and finding that out by overwriting it
// is expensive.
size_t devicetreeReservations(const FdtHeader *fdt, MemoryRange *ranges, size_t capacity) {
  auto base = reinterpret_cast<const uint8_t *>(fdt);
  auto entry = reinterpret_cast<const uint32_t *>(base + readBigEndian(fdt->reservedMemoryOffset));
  size_t found = 0;

  for (;;) {
    auto cells = entry;
    auto start = readCells(cells, 2);
    auto size = readCells(cells, 2);
    entry += 4;

    if (!start && !size) {
      return found;
    }

    if (found < capacity) {
      ranges[found] = {start, size};
    }

    ++found;
  }
}

// A node is matched on its compatible property, which is a list of NUL-separated strings ordered
// most specific first -- so this looks through the whole list rather than at the first entry.
//
// The register windows come from reg, decoded with the cell counts the node's parent declares. Only
// nodes directly under the root are looked at, which is where a board puts its interrupt controller
// and its timer, and it means the parent is always the root.
size_t devicetreeRegisters(const FdtHeader *fdt, const char *compatible, MemoryRange *ranges,
                           size_t capacity) {
  uint32_t addressCells = 2;
  uint32_t sizeCells = 1;

  const uint32_t *reg = nullptr;
  uint32_t regLength = 0;
  bool matched = false;
  size_t found = 0;

  walk(
      fdt,
      [&](unsigned depth, const char *) {
        if (depth == 2) {
          reg = nullptr;
          regLength = 0;
          matched = false;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if (depth == 1) {
          if (!strcmp(name, "#address-cells")) {
            addressCells = readBigEndian(*value);
          } else if (!strcmp(name, "#size-cells")) {
            sizeCells = readBigEndian(*value);
          }
        } else if ((depth == 2) && !found) {
          if (!strcmp(name, "compatible")) {
            auto entry = reinterpret_cast<const char *>(value);
            auto end = entry + length;
            for (; entry < end; entry += strlen(entry) + 1) {
              if (!strcmp(entry, compatible)) {
                matched = true;
                break;
              }
            }
          } else if (!strcmp(name, "reg")) {
            reg = value;
            regLength = length;
          }
        }
      },
      [&](unsigned depth, const char *) {
        if ((depth != 2) || !matched || !reg || found) {
          return;
        }

        auto stride = addressCells + sizeCells;
        auto cellCount = regLength / sizeof(uint32_t);
        for (uint32_t offset = 0; offset + stride <= cellCount; offset += stride) {
          auto cells = reg + offset;
          auto start = readCells(cells, addressCells);
          auto size = readCells(cells, sizeCells);

          if (found < capacity) {
            ranges[found] = {start, size};
          }

          ++found;
        }
      });

  return found;
}

// The interrupts property, decoded through the GIC's binding: three cells each, being the kind of
// interrupt, its number within that kind, and its trigger flags. A private interrupt is numbered
// from the base of that range and a shared one from the base of its own, which is what turns the
// devicetree's number into the one the controller uses.
//
// Three cells because the interrupt controller's #interrupt-cells says so, and this kernel requires
// a GICv3, whose binding fixes it at three.
size_t devicetreeInterrupts(const FdtHeader *fdt, const char *compatible, unsigned *interrupts,
                            size_t capacity) {
  constexpr uint32_t kCells = 3;
  constexpr uint32_t kKindPrivate = 1;

  const uint32_t *property = nullptr;
  uint32_t propertyLength = 0;
  bool matched = false;
  size_t found = 0;

  walk(
      fdt,
      [&](unsigned depth, const char *) {
        if (depth == 2) {
          property = nullptr;
          propertyLength = 0;
          matched = false;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if ((depth != 2) || found) {
          return;
        }

        if (!strcmp(name, "compatible")) {
          auto entry = reinterpret_cast<const char *>(value);
          auto end = entry + length;
          for (; entry < end; entry += strlen(entry) + 1) {
            if (!strcmp(entry, compatible)) {
              matched = true;
              break;
            }
          }
        } else if (!strcmp(name, "interrupts")) {
          property = value;
          propertyLength = length;
        }
      },
      [&](unsigned depth, const char *) {
        if ((depth != 2) || !matched || !property || found) {
          return;
        }

        auto cellCount = propertyLength / sizeof(uint32_t);
        for (uint32_t offset = 0; offset + kCells <= cellCount; offset += kCells) {
          auto cells = property + offset;
          auto kind = readBigEndian(cells[0]);
          auto number = readBigEndian(cells[1]);

          if (found < capacity) {
            interrupts[found] = (kind == kKindPrivate) ? kPrivateInterruptBase + number
                                                       : kSharedInterruptBase + number;
          }

          ++found;
        }
      });

  return found;
}
} // namespace desktop::kernel::boot
