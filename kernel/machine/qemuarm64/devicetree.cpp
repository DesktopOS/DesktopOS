/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Devicetree
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include <algorithm>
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
    DbgPrintf("Devicetree at %lx, %u bytes (from x0)", fromRegister,
              readBigEndian(header->totalSize));
    return header;
  }

  for (physaddr_t candidate = kRamBase; candidate < kRamBase + physaddr_t{kPageSize} * 16;
       candidate += kPageSize) {
    if (auto header = validate(candidate)) {
      DbgPrintf("Devicetree at %lx, %u bytes (found below the kernel; x0 held %lx)", candidate,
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

// The boot command line, from /chosen. This is where every devicetree firmware leaves what it was
// told to pass -- QEMU writes -append here, the Pi's firmware writes cmdline.txt -- and it is the
// counterpart of the PC's Multiboot2 command line tag.
//
// What comes back points into the blob and is not necessarily terminated, so the length comes with
// it. The caller copies; nothing here may keep a pointer into a tree that stops being mapped.
bool devicetreeBootArguments(const FdtHeader *fdt, const char *&text, size_t &length) {
  const char *found = nullptr;
  uint32_t size = 0;

  walk(
      fdt, [](unsigned, const char *) {},
      [&](unsigned depth, const char *node, const char *name, const uint32_t *value,
          uint32_t valueLength) {
        if ((depth != 2) || strcmp(node, "chosen") || strcmp(name, "bootargs")) {
          return;
        }

        found = reinterpret_cast<const char *>(value);
        size = valueLength;
      },
      [](unsigned, const char *) {});

  if (!found) {
    return false;
  }

  text = found;
  length = size;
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

// Finds the message interrupt controller wherever it is nested beneath the GIC, and the PCI host
// bridge whose msi-map names it. QEMU places either kind one level below the interrupt controller,
// so the root-only register helper above is deliberately not enough here. The map is retained as a
// range instead of expanded into 65,536 entries: PCI requester IDs are translated only when a
// driver asks for a vector.
//
// Both kinds are looked for in the one walk, because which one a board has is not a preference: a
// guest whose interrupt controller is a hypervisor's own is given a GICv2m frame because there is
// no translation service to give it.
bool devicetreeMessageInterrupts(const FdtHeader *fdt, MessageInterruptDescription &description) {
  constexpr unsigned kMaxDepth = 16;

  struct Node {
    uint32_t childAddressCells = 2;
    uint32_t childSizeCells = 1;
    uint32_t parentAddressCells = 2;
    uint32_t parentSizeCells = 1;
    const uint32_t *reg = nullptr;
    uint32_t regLength = 0;
    const uint32_t *msiMap = nullptr;
    uint32_t msiMapLength = 0;
    uint32_t msiMapMask = 0xffffffffu;
    uint32_t phandle = 0;
    MessageInterruptKind kind = MessageInterruptKind::kNone;
  } nodes[kMaxDepth + 1];

  uint32_t controllerPhandle[3] = {};
  MemoryRange controllerRegisters[3];

  // One PCI host is sufficient for the supported virt machine. Remember its map until the whole
  // tree has been walked because the host and ITS may occur in either order.
  const uint32_t *map = nullptr;
  uint32_t mapLength = 0;
  uint32_t mapMask = 0xffffffffu;

  walk(
      fdt,
      [&](unsigned depth, const char *) {
        if (depth > kMaxDepth) {
          return;
        }

        nodes[depth] = Node();
        if (depth > 1) {
          nodes[depth].parentAddressCells = nodes[depth - 1].childAddressCells;
          nodes[depth].parentSizeCells = nodes[depth - 1].childSizeCells;
        }
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if (depth > kMaxDepth) {
          return;
        }

        auto &node = nodes[depth];
        if (!strcmp(name, "#address-cells") && (length >= sizeof(uint32_t))) {
          node.childAddressCells = readBigEndian(*value);
        } else if (!strcmp(name, "#size-cells") && (length >= sizeof(uint32_t))) {
          node.childSizeCells = readBigEndian(*value);
        } else if (!strcmp(name, "compatible")) {
          auto entry = reinterpret_cast<const char *>(value);
          auto end = entry + length;
          while (entry < end) {
            if (!strcmp(entry, "arm,gic-v3-its")) {
              node.kind = MessageInterruptKind::kIts;
              break;
            }
            if (!strcmp(entry, "arm,gic-v2m-frame")) {
              node.kind = MessageInterruptKind::kV2m;
              break;
            }
            entry += strlen(entry) + 1;
          }
        } else if (!strcmp(name, "reg")) {
          node.reg = value;
          node.regLength = length;
        } else if ((!strcmp(name, "phandle") || !strcmp(name, "linux,phandle")) &&
                   (length >= sizeof(uint32_t))) {
          node.phandle = readBigEndian(*value);
        } else if (!strcmp(name, "msi-map")) {
          node.msiMap = value;
          node.msiMapLength = length;
        } else if (!strcmp(name, "msi-map-mask") && (length >= sizeof(uint32_t))) {
          node.msiMapMask = readBigEndian(*value);
        }
      },
      [&](unsigned depth, const char *) {
        if (depth > kMaxDepth) {
          return;
        }

        auto &node = nodes[depth];
        if ((node.kind != MessageInterruptKind::kNone) && node.reg && node.phandle) {
          auto stride = node.parentAddressCells + node.parentSizeCells;
          if ((node.regLength / sizeof(uint32_t)) >= stride) {
            auto cells = node.reg;
            auto index = static_cast<unsigned>(node.kind);
            controllerRegisters[index].start = readCells(cells, node.parentAddressCells);
            controllerRegisters[index].size = readCells(cells, node.parentSizeCells);
            controllerPhandle[index] = node.phandle;
          }
        }

        if (node.msiMap && node.msiMapLength) {
          map = node.msiMap;
          mapLength = node.msiMapLength;
          mapMask = node.msiMapMask;
        }
      });

  if (!map) {
    return false;
  }

  // Each standard msi-map entry is requester base, controller phandle, controller specifier and
  // length. Select the entry that points at one of the controllers found above.
  auto cells = map;
  auto end = map + mapLength / sizeof(uint32_t);
  while (cells + 4 <= end) {
    auto requesterBase = readBigEndian(cells[0]);
    auto parent = readBigEndian(cells[1]);
    auto deviceBase = readBigEndian(cells[2]);
    auto count = readBigEndian(cells[3]);
    cells += 4;

    if (!count) {
      continue;
    }

    for (auto kind : {MessageInterruptKind::kIts, MessageInterruptKind::kV2m}) {
      auto index = static_cast<unsigned>(kind);
      if (!controllerPhandle[index] || (parent != controllerPhandle[index])) {
        continue;
      }

      description.kind = kind;
      description.registers = controllerRegisters[index];
      description.requesterBase = requesterBase;
      description.deviceBase = deviceBase;
      description.requesterCount = count;
      description.requesterMask = mapMask;
      return true;
    }
  }

  return false;
}

// Every device the tree describes, as the device table means one.
//
// A node is a device when it has a compatible property. That is what the specification makes the
// test -- a node without one is something the writer used to organise its own description, and a
// container no driver can ever claim does not belong in front of every driver that looks.
//
// Each compatible string becomes one `dt:` identifier, in the order the property lists them, which
// the binding that defines the property already orders most specific first. Nothing here sorts
// them: an order invented by the kernel would be a specificity ranking it has no way to know.
//
// Addresses are only written down where they are known to be the processor's. A node directly below
// the root always is; below that it is only true when every bus in between passes addresses through
// unchanged, which is what an empty ranges property says. A bus that translates -- the PCIe host
// bridge is the one on this board -- has its children left out entirely rather than described with
// an address that means something only to the bus, because a wrong physical address handed to a
// driver is worse than a device nobody knew about. Translation arrives with the phase that
// enumerates that bridge from user space.
size_t devicetreeDevices(const FdtHeader *fdt, DeviceTableBuilder &builder) {
  // Deeper than anything these boards describe, and a bound rather than a guess: a tree that nests
  // past this has its deeper nodes left out, which is visible, where an unbounded walk over a
  // corrupt tree is a kernel stack that ran out.
  constexpr unsigned kMaxDepth = 16;

  // Three cells because the interrupt controller's #interrupt-cells says so, and this kernel
  // requires a GICv3, whose binding fixes it at three: the kind of interrupt, its number within
  // that kind, and its trigger flags.
  constexpr uint32_t kInterruptCells = 3;
  constexpr uint32_t kKindPrivate = 1;

  // The low four bits of the flags cell, as the GIC binding defines them.
  constexpr uint32_t kTriggerMask = 0xf;
  constexpr uint32_t kEdgeFalling = 2;
  constexpr uint32_t kLevelHigh = 4;
  constexpr uint32_t kLevelLow = 8;

  // What a node inherits from the node above it. #address-cells and #size-cells are not inherited
  // -- the specification gives each node its own defaults -- so these are what a node declared for
  // its children rather than what it uses itself, and a node's reg is read with its parent's.
  struct Level {
    uint32_t addressCells = 2;
    uint32_t sizeCells = 1;
    bool translatable = false;
    bool emptyRanges = false;
  };

  std::vector<Level> levels(kMaxDepth);
  std::vector<DeviceTableEntry> pending(kMaxDepth);

  // Held as the node is read and decoded when it closes, because the properties that matter arrive
  // in whichever order the writer chose and reg cannot be read before the cell counts are known.
  std::vector<const uint32_t *> reg(kMaxDepth, nullptr);
  std::vector<uint32_t> regLength(kMaxDepth, 0);
  std::vector<const uint32_t *> ranges(kMaxDepth, nullptr);
  std::vector<uint32_t> rangesLength(kMaxDepth, 0);
  std::vector<const uint32_t *> interrupts(kMaxDepth, nullptr);
  std::vector<uint32_t> interruptLength(kMaxDepth, 0);
  std::vector<bool> disabled(kMaxDepth, false);

  size_t found = 0;

  walk(
      fdt,
      [&](unsigned depth, const char *name) {
        if (depth >= kMaxDepth) {
          return;
        }

        auto &level = levels[depth];
        level = Level();
        level.translatable = (depth == 2) || ((depth > 2) && levels[depth - 1].translatable &&
                                              levels[depth - 1].emptyRanges);

        pending[depth].clear();
        pending[depth].name = name;
        reg[depth] = nullptr;
        regLength[depth] = 0;
        ranges[depth] = nullptr;
        rangesLength[depth] = 0;
        interrupts[depth] = nullptr;
        interruptLength[depth] = 0;
        disabled[depth] = false;
      },
      [&](unsigned depth, const char *, const char *name, const uint32_t *value, uint32_t length) {
        if (!depth || (depth >= kMaxDepth)) {
          return;
        }

        if (!strcmp(name, "#address-cells")) {
          levels[depth].addressCells = readBigEndian(*value);
        } else if (!strcmp(name, "#size-cells")) {
          levels[depth].sizeCells = readBigEndian(*value);
        } else if (!strcmp(name, "ranges")) {
          // Present and empty is a bus that passes its children's addresses through unchanged.
          // Present and not empty is one that translates them, and nothing here can follow that.
          levels[depth].emptyRanges = !length;
          ranges[depth] = value;
          rangesLength[depth] = length;
        } else if (!strcmp(name, "compatible")) {
          auto entry = reinterpret_cast<const char *>(value);
          auto end = entry + length;
          for (; entry < end; entry += strlen(entry) + 1) {
            if (*entry) {
              pending[depth].identifier(std::string("dt:") + entry);
            }
          }
        } else if (!strcmp(name, "status")) {
          // Anything but okay is a device the firmware is telling us not to use. Absent means it is
          // in use, which is why this only ever sets the flag.
          auto text = reinterpret_cast<const char *>(value);
          auto okay = length && (!strcmp(text, "okay") || !strcmp(text, "ok"));
          disabled[depth] = !okay;
        } else if (!strcmp(name, "reg")) {
          reg[depth] = value;
          regLength[depth] = length;
        } else if (!strcmp(name, "interrupts")) {
          interrupts[depth] = value;
          interruptLength[depth] = length;
        }
      },
      [&](unsigned depth, const char *) {
        if (!depth || (depth >= kMaxDepth)) {
          return;
        }

        // The root describes the machine rather than anything on it, and carries a compatible
        // property saying which board this is. It is not a device and is not reported as one.
        if (depth == 1) {
          return;
        }

        auto &device = pending[depth];
        if (disabled[depth] || !device.describesDevice()) {
          return;
        }

        if (!levels[depth].translatable) {
          DbgPrintf("%s sits where its addresses are not the processor's, so it is left out",
                    device.name.c_str());
          return;
        }

        if (reg[depth]) {
          // The parent's cell counts, not this node's: a node's own #address-cells describes what
          // it says about its children.
          auto addressCells = levels[depth - 1].addressCells;
          auto sizeCells = levels[depth - 1].sizeCells;
          auto stride = addressCells + sizeCells;
          auto cellCount = regLength[depth] / sizeof(uint32_t);

          for (uint32_t offset = 0; stride && (offset + stride <= cellCount); offset += stride) {
            auto cells = reg[depth] + offset;
            auto start = readCells(cells, addressCells);
            auto size = readCells(cells, sizeCells);
            device.reg(start, size);
          }
        }

        // A PCI host bridge's ranges are both its resource apertures and its address translation.
        // Keep only memory spaces: programs cannot issue PCI I/O-port transactions, and the first
        // child address cell's top byte identifies I/O (1), 32-bit memory (2), or 64-bit memory
        // (3) in the standard binding.
        if (ranges[depth] &&
            device.identifiers.end() != std::find(device.identifiers.begin(),
                                                  device.identifiers.end(),
                                                  "dt:pci-host-ecam-generic") &&
            (levels[depth].addressCells == 3)) {
          auto childAddressCells = levels[depth].addressCells;
          auto parentAddressCells = levels[depth - 1].addressCells;
          auto sizeCells = levels[depth].sizeCells;
          auto stride = childAddressCells + parentAddressCells + sizeCells;
          auto cellCount = rangesLength[depth] / sizeof(uint32_t);
          for (uint32_t offset = 0; stride && (offset + stride <= cellCount); offset += stride) {
            auto cells = ranges[depth] + offset;
            auto space = (readBigEndian(cells[0]) >> 24) & 3;
            if ((space != 2) && (space != 3)) {
              continue;
            }
            auto busCells = cells + 1;
            auto parentCells = cells + childAddressCells;
            auto extentCells = parentCells + parentAddressCells;
            auto busAddress = readCells(busCells, 2);
            auto address = readCells(parentCells, parentAddressCells);
            auto size = readCells(extentCells, sizeCells);
            if (size) {
              device.reg(address, size, busAddress);
            }
          }
        }

        if (interrupts[depth]) {
          auto cellCount = interruptLength[depth] / sizeof(uint32_t);
          for (uint32_t offset = 0; offset + kInterruptCells <= cellCount;
               offset += kInterruptCells) {
            auto cells = interrupts[depth] + offset;
            auto kind = readBigEndian(cells[0]);
            auto number = readBigEndian(cells[1]);
            auto trigger = readBigEndian(cells[2]) & kTriggerMask;

            uint32_t flags = 0;
            if ((trigger == kLevelHigh) || (trigger == kLevelLow)) {
              flags |= kInterruptLevel;
            }

            if ((trigger == kEdgeFalling) || (trigger == kLevelLow)) {
              flags |= kInterruptActiveLow;
            }

            device.interrupt((kind == kKindPrivate) ? kPrivateInterruptBase + number
                                                    : kSharedInterruptBase + number,
                             flags);
          }
        }

        builder.add(device);
        ++found;
      });

  return found;
}
} // namespace desktop::kernel::boot
