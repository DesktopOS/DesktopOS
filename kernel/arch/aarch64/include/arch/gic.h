/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Generic interrupt controller
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/types.h>
#include <kernel/memory.h>
#include <kernel/processor.h>

namespace desktop::kernel {
// Interrupt identifiers, as the GIC numbers them. The first sixteen are software generated and are
// what one processor interrupts another with; the next sixteen are private to a processor and are
// where the timers arrive; everything from 32 up is a shared peripheral.
constexpr unsigned kSoftwareInterruptCount = 16;

// The two software generated interrupts the kernel raises on itself: one to make a processor look
// at what it should be running, and one to make it run its deferred procedure calls. They are the
// counterparts of the x86-64 scheduler and DPC vectors, and their priorities come from the levels
// those run at.
constexpr unsigned kSchedulerInterrupt = 0;
constexpr unsigned kDpcInterrupt = 1;

// And the third, which is one processor asking every other to run something for it. At Irql::kIpi,
// above the two above and below the timer, exactly as the x86-64 vector is.
constexpr unsigned kIpiInterrupt = 2;

// And the fourth, which is a panic telling every other processor to stop writing to the console.
constexpr unsigned kHaltInterrupt = 3;
constexpr unsigned kPrivateInterruptBase = 16;
constexpr unsigned kSharedInterruptBase = 32;

// How many the kernel will dispatch. Shared interrupts on the virt board run to 32 plus the number
// of virtio-mmio slots, and then to the end of the sixty-four lines a GICv2m frame raises messages
// on, so this covers the whole of what that machine can raise.
constexpr unsigned kInterruptCount = 144;

// An ITS delivers a message as an LPI, which is a number space of its own, so those are translated
// into logical lines above everything the distributor can raise. Keeping the two apart means no PCI
// or driver code needs to know an ITS exists. A GICv2m frame needs none of this: it raises an
// ordinary shared interrupt, and its logical line is that interrupt.
constexpr unsigned kMessageInterruptCount = 32;
constexpr unsigned kMessageInterruptBase = kInterruptCount;
constexpr unsigned kLogicalInterruptCount = kInterruptCount + kMessageInterruptCount;
constexpr unsigned kLpiBase = 8192;

// The GIC's own priority scale, from an Irql. Priorities run the other way round from interrupt
// protection levels -- in the GIC a lower number is a more important interrupt -- and ICC_PMR_EL1
// masks everything whose priority is numerically greater than or equal to it. So raising the
// protection level lowers the mask, and this is the one place that inversion is expressed.
//
// Only the top four bits are used. GICv3 implements at least five, and QEMU implements five, so a
// step of 16 is always a step the hardware can tell apart.
constexpr uint8_t priorityForIrql(Irql irql) {
  return static_cast<uint8_t>((static_cast<unsigned>(Irql::kHigh) - static_cast<unsigned>(irql))
                              << 4);
}

static_assert(priorityForIrql(Irql::kNormal) == 0xf0);
static_assert(priorityForIrql(Irql::kHigh) == 0x00);
static_assert(priorityForIrql(Irql::kTimer) < priorityForIrql(Irql::kSync));

// Where the machine found the controller. The distributor is shared by every processor and the
// redistributors are one frame per processor, both named by the board's devicetree rather than
// assumed.
// The CPU interface's priority mask, which Irql is. Called from initializeExceptionHandling,
// because it has to be right before the first lock and long before the devicetree has been read for
// the addresses the rest of the controller needs.
void initializeInterruptProtection();

void initializeInterruptController(physaddr_t distributor, physaddr_t redistributor);

// What a board's message interrupt controller can do, which is the whole of what the rest of the
// kernel ever asks of one. A board has at most one, and which one it is decides nothing above this
// struct: an ITS translates a device's write into an LPI, a GICv2m frame turns the same write into
// a shared interrupt, and either way a driver is handed a line to install a handler on and an
// address and value to write.
struct MessageInterruptController {
  bool (*allocate)(uint32_t requester, unsigned &line);
  void (*release)(uint32_t requester, unsigned line);
  bool (*target)(uint32_t requester, unsigned line, uint64_t &address, uint32_t &data);
};

void installMessageInterruptController(const MessageInterruptController &controller);

// Builds the ITS tables described by firmware and connects its LPIs to the logical message lines
// above. False leaves message interrupts unavailable while wired interrupts continue to work.
bool initializeMessageInterruptController(physaddr_t registers, physaddr_t redistributors,
                                          uint32_t requesterBase, uint32_t deviceBase,
                                          uint32_t requesterCount, uint32_t requesterMask);

// The other kind, and the only kind a guest under a hypervisor whose GIC is the host's can be
// given: a frame of registers a device writes an interrupt number into. False for a frame that
// describes no usable range, which again leaves wired interrupts working.
bool initializeV2mMessageInterrupts(physaddr_t registers);

// The half of the controller that belongs to one processor: its own redistributor, and its own CPU
// interface. Called once by the processor the kernel booted on, from the function above, and once
// by every processor the kernel starts afterwards.
void initializeProcessorInterrupts();

// Unmasks an interrupt and gives it the priority that goes with the protection level it is to be
// serviced at. Handlers are attached separately, through installInterruptHandler.
void enableInterrupt(unsigned interrupt, Irql irql);

// Raises a software generated interrupt on the processor with the given affinity, or on this one.
//
// Not the interrupt routing mode bit at 40, which is the obvious way to say "everyone" and means
// every processor *except* this one -- so using it to interrupt yourself sends the interrupt
// nowhere at all, silently.
void sendInterrupt(uint64_t affinity, unsigned interrupt);
void sendSelfInterrupt(unsigned interrupt);

// Raises a shared interrupt from software. The only way to deliver one on a board where nothing is
// wired to that line, and so what the interrupt object's self test uses; nothing else should.
void setInterruptPending(unsigned interrupt);

// This processor's affinity, as MPIDR_EL1 gives it: the identifier a target is named by above, and
// what the interrupt controller routes a shared interrupt to.
inline uint64_t readAffinity() {
  uint64_t mpidr;
  asm volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
  return mpidr & 0xff00ffffff;
}

struct TrapFrame;

// Services every interrupt that has arrived, and says whether one of them asked this processor to
// choose another thread -- which the caller has to act on, because switching threads means leaving
// on a stack this cannot get to.
uint64_t dispatchInterrupt(TrapFrame *frame);

// The body of the interprocessor interrupt, in processor.cpp beside the call that raises it.
void runInterprocessorCalls();
} // namespace desktop::kernel
