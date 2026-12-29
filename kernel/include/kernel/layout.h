/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel address space layout
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>

// Where the kernel's image and regions are, chosen once at boot. See kernel/layout.md.
namespace desktop::kernel {

// Each field holds the fixed layout until boot chooses one, and keeps it with the boot option
// aslr=0.
struct KernelLayout {
  // Where the image's first byte, its ELF header, is in physical memory: where the firmware loaded
  // it. Zero until placeKernel. Read through virtualAddressToPhysical in <kernel/boot.h>.
  uint64_t imagePhysical;

  // Added to every address the image was linked at: where it runs, less where it was linked. A
  // multiple of 2 MB.
  uintptr_t slide;

  // Where the direct map starts. 1 GB aligned.
  uintptr_t directMap;

  // What a physical address and its place in the direct map differ by: directMap less the physical
  // address the map starts at, which is the gigabyte holding the machine's lowest memory. The one
  // field placeKernel does not write: initializePageDatabase does, with the map itself, once it
  // knows where memory is. Until then nothing is in the map.
  uintptr_t directMapOffset;

  // The start of the pool's 1 GB arena.
  uintptr_t pool;

  // 1 GB for what boot maps before the pool exists: the firmware framebuffer on the PC, and on
  // aarch64 the gigabyte of physical address space the serial port is in, as Device memory.
  uintptr_t earlyDevices;

  // The physical address of that gigabyte on aarch64, which boot takes from the devicetree. Unused
  // on x86-64.
  uint64_t earlyDevicesPhysical;

  // The level 4 slot of the recursive self map on x86-64. Unused on aarch64, which has none.
  unsigned selfMapSlot;

  // What the layout was drawn from, as kLayoutFrom* bits. Zero for the fixed layout.
  unsigned sources;
};

// Firmware randomness: the PC loader's EFI_RNG_PROTOCOL seed, a devicetree's /chosen/kaslr-seed
// or /chosen/rng-seed.
constexpr unsigned kLayoutFromFirmware = 1;

// The processor's random instruction: RDSEED or RDRAND, or RNDR.
constexpr unsigned kLayoutFromProcessor = 2;

// A free-running counter: the time stamp counter, or the generic timer's. Always added, and the
// only input a machine with neither of the others has, so its layout is guessable.
constexpr unsigned kLayoutFromCounter = 4;

// Written only during boot, by the one processor then running, and read without a lock afterwards.
extern KernelLayout Layout;

// The address `address` has in the linked image, which is what the debug symbols and
// tools/trace-report.py name: inside the image, `address` less the slide; anything else, `address`.
// What the kernel prints or records for symbolizing on another machine goes through this, so a
// panic's return addresses and a trace's kernel frames read against Kernel.dbg whatever the slide.
uintptr_t kernelLinkAddress(uintptr_t address);

namespace boot {

// Randomness gathered for placeKernel, mixed into a ChaCha20 key. Each add is folded into the key
// whole, so more input never makes the layout more predictable.
class LayoutEntropy {
public:
  void add(const void *data, size_t length, unsigned source);
  void addWord(uint64_t value, unsigned source) { add(&value, sizeof(value), source); }

  // Fills `out` with 64 bytes of keystream for block `counter`.
  void block(uint32_t counter, uint8_t *out) const;
  unsigned sources() const { return sources_; }

private:
  uint8_t key_[32] = {};
  unsigned sources_ = 0;
};

// Chooses the layout, maps the image where it will run, relocates it there, and returns the slide.
// `imagePhysical` is where the image was loaded. `randomize` false keeps the fixed layout.
//
// Called by the boot processor's entry code while it runs at the image's link address, before the
// static constructors and before anything installs exception handling. Everything it calls must
// therefore be plain code: no output, no allocation, no exceptions, and no stores of pointers into
// the image, which the relocation would not see. Each machine's placeKernel gathers the entropy
// and calls it.
uintptr_t layoutKernel(const LayoutEntropy &entropy, uint64_t imagePhysical, bool randomize);

// The machine's entry, from the boot processor's entry code: the PC passes its BootInfo's physical
// address, a devicetree board its devicetree's. Both pass the physical address of the image.
uintptr_t placeKernel(uintptr_t firmwareArgument, uint64_t imagePhysical);

// Installs the boot page table entries the chosen layout needs before the kernel's own address
// space exists: the direct map's level 3 tables at Layout.directMap, the self map on x86-64, the
// Device gigabyte at Layout.earlyDevices on aarch64, and the image at `virtualStart` with 2 MB
// pages over [physicalStart, physicalStart + size) when `virtualStart` differs from where it was
// linked. Both starts are 2 MB aligned. Defined per architecture.
void archMapKernelLayout(uintptr_t virtualStart, uint64_t physicalStart, size_t size);

// Reports the layout to the log, once the console works.
void reportKernelLayout();

#ifdef DBG
// Checks that the image was relocated to where it runs and that no two regions share a slot.
void layoutSelfTest();
#endif

} // namespace boot
} // namespace desktop::kernel
