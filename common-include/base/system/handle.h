/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Handles and the handle system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stdint.h>

// Handle types are in desktop:: rather than desktop::base:: because both sides of a call use them,
// and the generated kernel handlers in desktop::kernel::syscall would not find names in
// desktop::base.
namespace desktop {

// A process-local reference to a kernel object, and the argument type for calls taking a handle of
// any kind. The value is a slot and generation only the kernel interprets, so nothing here reads it
// except to test for zero.
class Handle {
public:
  constexpr Handle() = default;
  constexpr explicit Handle(uint64_t value) : value_(value) {}

  // Necessary but not sufficient: a nonzero handle may still refer to nothing (closed or never
  // opened), which the call reports as SystemCallError::kBadFile.
  constexpr bool isValid() const { return value_ != 0; }

  constexpr explicit operator uint64_t() const { return value_; }

  // The cast tools/syscalls.py emits when passing an argument register.
  constexpr explicit operator long() const { return static_cast<long>(value_); }

private:
  // Every bit is the kernel's: a 32-bit generation above a 32-bit table slot. Anything storing a
  // handle keeps all 64: a value narrowed to its slot has generation zero, which names nothing or,
  // for the first few slots, one of the reserved handles below.
  uint64_t value_ = 0;
};

// A handle to one kind of object. Tag is never defined; it only makes different kinds distinct
// types.
//
// Each converts to Handle, so calls taking any handle accept these directly, while converting back
// or between kinds must be explicit. Deriving rather than wrapping makes the conversion free.
template <typename Tag> class TypedHandle : public Handle {
public:
  constexpr TypedHandle() = default;
  constexpr explicit TypedHandle(uint64_t value) : Handle(value) {}
};

// Deduced from both operands rather than taking two Handles, so handles of different kinds are not
// compared through their conversions to Handle. Comparing a typed handle with a plain one needs a
// cast, which is rarely wanted.
//
// __is_base_of rather than std::is_base_of_v so this header only needs <stdint.h>: the kernel
// includes it as well as programs.
template <typename T>
  requires __is_base_of
(Handle, T) constexpr bool operator==(T lhs, T rhs) {
  return static_cast<uint64_t>(lhs) == static_cast<uint64_t>(rhs);
}

// Handle rights are immutable per-handle permissions, with a separate enum for each
// object kind. Only enums opting into kIsRights get the following operators.
template <typename T> inline constexpr bool kIsRights = false;
template <typename T>
concept RightsSet = kIsRights<T>;

// Defined here rather than taken from desktop/types.h's bitmask operators, which would pull in
// <type_traits> and <exception>. This header only depends on stdint, so anything can include it.
template <RightsSet T> constexpr T operator|(T lhs, T rhs) {
  return static_cast<T>(static_cast<uint64_t>(lhs) | static_cast<uint64_t>(rhs));
}

template <RightsSet T> constexpr T operator&(T lhs, T rhs) {
  return static_cast<T>(static_cast<uint64_t>(lhs) & static_cast<uint64_t>(rhs));
}

template <RightsSet T> constexpr T operator~(T value) {
  return static_cast<T>(~static_cast<uint64_t>(value));
}

// Whether `held` includes every right in `required`.
template <RightsSet T> constexpr bool hasRights(T held, T required) {
  return (held & required) == required;
}

// Rights every kind of handle has, at fixed positions. Every enumeration below restates them from
// here, so they cannot drift, and handleDuplicate, which does not know the handle's kind, can read
// them.
enum class CommonRights : uint64_t {
  kNone = 0,

  // Whether handleDuplicate may create another handle to the object.
  kDuplicate = 1ull << 0,

  // Whether the handle may be sent to another process. channelWrite checks it for every handle a
  // message carries.
  kTransfer = 1ull << 1,

  // Whether the handle may be used to be notified on a port when the object becomes ready. Common
  // to all kinds for the same reason as the two above: objectWaitAsync does not know the handle's
  // kind.
  //
  // Distinct from the right to act on readiness: a port's kWait permits taking packets; this
  // permits being told there are some.
  kObserve = 1ull << 2,

  kAll = kDuplicate | kTransfer | kObserve
};

template <> inline constexpr bool kIsRights<CommonRights> = true;

// A rights set with its kind erased, as the kernel stores rights and as they cross a system call.
// Handle is to PagesetHandle as this is to PagesetRights: code reasoning about a particular kind
// uses the typed form, and this form is used where the kind is unknown.
class HandleRights {
public:
  constexpr HandleRights() = default;

  // The cast tools/syscalls.py emits when reading an argument register.
  constexpr explicit HandleRights(uint64_t value) : value_(value) {}

  // Explicit in both directions. An implicit conversion would let hasRights(pagesetRights,
  // ProcessRights::kControl) compile through two conversions, which the typed enumerations
  // exist to prevent.
  template <RightsSet T>
  constexpr explicit HandleRights(T value) : value_(static_cast<uint64_t>(value)) {}

  template <RightsSet T> constexpr T as() const { return static_cast<T>(value_); }

  constexpr explicit operator uint64_t() const { return value_; }

  // The cast tools/syscalls.py emits when passing an argument register.
  constexpr explicit operator long() const { return static_cast<long>(value_); }

private:
  uint64_t value_ = 0;
};

// What handleDuplicate is asked for to give the duplicate the original's own rights, whatever they
// are. A caller passing a handle on unchanged would otherwise have to know exactly which rights it
// holds: a pageset's creator, for instance, has kRevoke only if it asked for it. No kind defines
// this bit.
inline constexpr HandleRights kSameRights{1ull << 63};

// The only two untyped checks. Subset testing means the same whatever the bits mean, and the common
// rights are at positions every kind agrees on, so handleDuplicate can check both without knowing
// the kind.
//
// Anything about what a right permits needs the kind and uses the typed form. Neither of these
// accepts a typed argument, since erasing a kind is explicit.
constexpr bool hasRights(HandleRights held, HandleRights required) {
  return (static_cast<uint64_t>(held) & static_cast<uint64_t>(required)) ==
         static_cast<uint64_t>(required);
}

constexpr bool hasRights(HandleRights held, CommonRights required) {
  return hasRights(held.as<CommonRights>(), required);
}

// Which pairs of kinds agree on the meaning of their shared bits. Numbering rights by meaning makes
// conversion possible, not correct: bit two means different things for an address space and a
// process, so a mask alone would rename rights rather than drop them. A pair declares agreement
// here; every other pair does not compile.
template <typename From, typename To> inline constexpr bool kSharesRights = false;

// Converts rights between two kinds that share them. Only the bits `To` defines survive, so rights
// the destination lacks are dropped.
//
// This is the only sanctioned conversion between rights kinds. Any other belongs here, with a
// statement of why the kinds agree, not in a cast at the call site.
template <RightsSet To, RightsSet From>
  requires kSharesRights<From, To>
constexpr To sharedRights(From rights) {
  return static_cast<To>(static_cast<uint64_t>(rights) & static_cast<uint64_t>(To::kAll));
}

// The rights enumeration for a handle kind, for wrappers that need to name it.
template <typename Tag> struct RightsOf;

// A handle's object type as a value. The handle kinds above are compile-time only, which suits code
// writing a handle down, but a receiver given a number by another process has nothing to compare it
// against. This is sent back with handles received in a message.
enum class ObjectType : uint32_t {
  kNone = 0,
  kAddressSpace,
  kChannel,
  kPageset,
  kPort,
  kProcess,
  kThread,
  kTimer,
  kVmar,
  kSystem,
  kInterrupt,
  kPager,
  kPressure,
  kEvent,
  kException,
  kSuspend,
  kDevice,
  kAttention,
  kGuest,
  kVcpu
};

// The object type for a handle kind, so a receiver can check what it was told against what it
// expected. The counterpart of RightsOf.
template <typename Tag> struct ObjectTypeOf;

// A handle as received from another process, with its object type and rights.
//
// Reported with the handle so that a receiver checking what it was sent needs no further call.
// objectInfo (object.h) reports the same and more, such as a pageset's size.
//
// `reserved` is written as zero: this structure is copied from the kernel stack, and an unwritten
// field would leak it.
struct HandleInfo {
  Handle handle;
  HandleRights rights;
  ObjectType type;
  uint32_t reserved;
};

// Each handle kind is a distinct type, so passing the wrong kind does not compile. Each kind's
// handle, rights and default set are declared together below.

// Reserved handles name the current process and thread with all rights, and the current address
// space with the rights the process was given (see AddressSpaceRights). Their zero generation
// cannot occur in an installed handle. They are not table entries: duplicate one before closing,
// waiting on, or transferring it.

struct AddressSpaceTag;
using AddressSpaceHandle = TypedHandle<AddressSpaceTag>;

// Read, write and execute limit every mapping placed anywhere in the address space: a reservation
// takes them from the address space handle it was made through, so a handle lacking one can never
// produce memory with it.
//
// kExecute is how executable memory is controlled. A process's kCurrentAddressSpace lacks it unless
// it was granted with processSetAddressSpaceRights, so an ordinary program can neither map nor
// protect memory executable, and processWriteMemory will not write its code. The Loader holds it to
// place programs' code, and grants it to a program whose manifest asks for `jit`; see
// library/loader.md#executable-memory.
enum class AddressSpaceRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kRead = 1ull << 3,
  kWrite = 1ull << 4,
  kExecute = 1ull << 5,

  // Whether addresses may be reserved.
  kAlloc = 1ull << 6,

  kAll = kDuplicate | kTransfer | kObserve | kRead | kWrite | kExecute | kAlloc
};

template <> inline constexpr bool kIsRights<AddressSpaceRights> = true;
template <> struct RightsOf<AddressSpaceTag> {
  using Type = AddressSpaceRights;
};
template <> struct ObjectTypeOf<AddressSpaceTag> {
  static constexpr ObjectType kValue = ObjectType::kAddressSpace;
};

// The calling process's address space, for a program working in its own memory rather than a
// process it created.
inline constexpr AddressSpaceHandle kCurrentAddressSpace{3};

struct ChannelTag;
using ChannelHandle = TypedHandle<ChannelTag>;

// Reading and writing are separate, as sending and waiting are for ports, so an end can be
// restricted to one direction. Both ends of a new channel have every right; handleDuplicate creates
// weaker ones.
//
// kTransfer is checked for every handle a message carries as well as for the end written to, so a
// handle without it can never leave the process.
enum class ChannelRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kRead = 1ull << 3,
  kWrite = 1ull << 4,

  // Changing this end's user signal bits (channelSignal).
  kSignal = 1ull << 5,

  kAll = kDuplicate | kTransfer | kObserve | kRead | kWrite | kSignal
};

template <> inline constexpr bool kIsRights<ChannelRights> = true;
template <> struct RightsOf<ChannelTag> {
  using Type = ChannelRights;
};
template <> struct ObjectTypeOf<ChannelTag> {
  static constexpr ObjectType kValue = ObjectType::kChannel;
};

struct PagesetTag;
using PagesetHandle = TypedHandle<PagesetTag>;

// Read, write and execute are the protections a mapping of the pageset may request. vmarMap checks
// both the pageset and VMAR handles, so a mapping is never stronger than the weaker of the two.
enum class PagesetRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kRead = 1ull << 3,
  kWrite = 1ull << 4,
  kExecute = 1ull << 5,

  // Whether pages may be allocated. Separate from kWrite because touching existing pages and adding
  // new ones are different permissions.
  kAlloc = 1ull << 6,

  // Permanently invalidates every mapping and future fault. Kept by an owner lending bounded device
  // memory to another process, so the range is only reused once no mapping can reach its old
  // contents.
  kRevoke = 1ull << 7,

  // Marks a pager's own handle to a pageset it created, which pagerCreatePageset returns. A handle
  // carrying it does not count as holding the pageset in use (see kSignalUnused in object.h), so a
  // pager keeps it while learning whether anything else still does. Not a permission, so kAll
  // leaves it out; a pager gives out handles without it.
  kPager = 1ull << 8,

  kAll = kDuplicate | kTransfer | kObserve | kRead | kWrite | kExecute | kAlloc | kRevoke
};

template <> inline constexpr bool kIsRights<PagesetRights> = true;
template <> struct RightsOf<PagesetTag> {
  using Type = PagesetRights;
};
template <> struct ObjectTypeOf<PagesetTag> {
  static constexpr ObjectType kValue = ObjectType::kPageset;
};

struct PagerTag;
using PagerHandle = TypedHandle<PagerTag>;

// Creating pager-backed pagesets and answering their requests are separate rights, so a service can
// give a worker authority over existing pagesets without letting it create new ones.
enum class PagerRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  // A pager raises no signals, so this only lets objectSignals read zero; it is here because every
  // kind has the common rights.
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kCreatePageset = 1ull << 3,
  kManagePageset = 1ull << 4,

  kAll = kDuplicate | kTransfer | kObserve | kCreatePageset | kManagePageset
};

template <> inline constexpr bool kIsRights<PagerRights> = true;
template <> struct RightsOf<PagerTag> {
  using Type = PagerRights;
};
template <> struct ObjectTypeOf<PagerTag> {
  static constexpr ObjectType kValue = ObjectType::kPager;
};

struct PortTag;
using PortHandle = TypedHandle<PortTag>;

// Sending and waiting are separate: a server keeps both and gives each client kSend alone, which
// can queue packets but not take anyone else's.
enum class PortRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kSend = 1ull << 3,
  kWait = 1ull << 4,

  kAll = kDuplicate | kTransfer | kObserve | kSend | kWait
};

template <> inline constexpr bool kIsRights<PortRights> = true;
template <> struct RightsOf<PortTag> {
  using Type = PortRights;
};
template <> struct ObjectTypeOf<PortTag> {
  static constexpr ObjectType kValue = ObjectType::kPort;
};

struct SystemTag;
using SystemHandle = TypedHandle<SystemTag>;

// Authority over system-wide operations that do not act on an object the caller already has. The
// kernel creates one all-rights handle for the initial Loader; every other is a weaker duplicate
// the Loader passed on.
//
// These rights describe operations, not system call numbers, which are generated and may change.
enum class SystemRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  // Creating pagesets over physical ranges that are not RAM the kernel hands out: device
  // registers, apertures and memory firmware keeps. See pagesetCreatePhysical.
  kCreatePhysicalPageset = 1ull << 3,

  // Claiming wired interrupt lines by number. See interruptCreate; a message interrupt comes from a
  // device instead.
  kCreateInterrupt = 1ull << 4,

  // Creating a device object, which carries a device's identity and the ports it decodes. Only the
  // Device Manager needs it: drivers are given their devices. See deviceCreate.
  kCreateDevice = 1ull << 5,

  // Accessing any of the machine's I/O ports from ring three, where the architecture has them,
  // which only firmware's interpreter needs: a driver is limited to its device's ports through the
  // device. Separate from physical memory authority because ports are a different space: a pageset
  // cannot refer to a port, and a port cannot be mapped. See ioPortsGrant.
  kGrantIoPorts = 1ull << 6,

  // Adding entropy to the kernel's random number generator, as hardware source drivers do. See
  // randomAdd.
  kSeedRandom = 1ull << 7,

  // Shutting down or restarting the machine. Separate because it ends every other process's work,
  // and nothing that only drives hardware needs it. See systemPower.
  kPowerOff = 1ull << 8,

  // Reading the kernel's copy of everything written to the debug port, which holds every program's
  // log lines. See debugLogRead.
  kReadLog = 1ull << 9,

  // Telling the kernel how processors may idle, from the firmware's description of them. See
  // systemIdleStates.
  kProcessorPower = 1ull << 10,

  // Setting the real-time clock, which every program's idea of the date follows. See clockSet.
  kSetClock = 1ull << 11,

  // Raising a process above normal priority, where it outranks every program at normal. No
  // manifest `system` name grants it: the Loader uses its own for a service's `priority` key. See
  // processSetPriority.
  kRaisePriority = 1ull << 12,

  // Marking a process essential, which the out-of-memory sweep never ends. No manifest `system`
  // name grants it: the Loader uses its own for a service's `essential` key. See
  // processSetEssential.
  kMarkEssential = 1ull << 13,

  // Reading and changing what the machine's firmware starts. See bootVariableRead.
  kBootVariables = 1ull << 14,

  // Creating virtual machines. See guestCreate.
  kVms = 1ull << 15,

  // Saying how much a person is using a process, which decides what memory is taken from first.
  // See processSetBand.
  kRankProcesses = 1ull << 16,

  kAll = kDuplicate | kTransfer | kObserve | kCreatePhysicalPageset | kCreateInterrupt |
      kCreateDevice | kGrantIoPorts | kSeedRandom | kPowerOff | kReadLog | kProcessorPower |
      kSetClock | kRaisePriority | kMarkEssential | kBootVariables | kVms | kRankProcesses
};

template <> inline constexpr bool kIsRights<SystemRights> = true;
template <> struct RightsOf<SystemTag> {
  using Type = SystemRights;
};
template <> struct ObjectTypeOf<SystemTag> {
  static constexpr ObjectType kValue = ObjectType::kSystem;
};

struct InterruptTag;
using InterruptHandle = TypedHandle<InterruptTag>;

// kAck lets the holder report that the device has been quieted so the line can be raised again.
// Without it a handle can watch a line but never unmask it, which suits a monitor but not a driver.
enum class InterruptRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kAck = 1ull << 3,

  kAll = kDuplicate | kTransfer | kObserve | kAck
};

template <> inline constexpr bool kIsRights<InterruptRights> = true;
template <> struct RightsOf<InterruptTag> {
  using Type = InterruptRights;
};
template <> struct ObjectTypeOf<InterruptTag> {
  static constexpr ObjectType kValue = ObjectType::kInterrupt;
};

struct DeviceTag;
using DeviceHandle = TypedHandle<DeviceTag>;

// A device as one driver drives it; see deviceCreate. Each right is one kind of request to the
// kernel on the device's behalf, so a driver could pass on part of its authority, though none does.
enum class DeviceRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),

  // Giving the device memory it can reach, and ending its use (deviceAllocate, deviceMap,
  // deviceUnmap, deviceInvalidate).
  kAllocate = 1ull << 3,

  // Allocating message interrupts the device signals (interruptCreateMessage).
  kInterrupt = 1ull << 4,

  // Using the device's I/O ports (deviceGrantPorts).
  kIoPorts = 1ull << 5,

  kAll = kDuplicate | kTransfer | kObserve | kAllocate | kInterrupt | kIoPorts
};

template <> inline constexpr bool kIsRights<DeviceRights> = true;
template <> struct RightsOf<DeviceTag> {
  using Type = DeviceRights;
};
template <> struct ObjectTypeOf<DeviceTag> {
  static constexpr ObjectType kValue = ObjectType::kDevice;
};

struct ProcessTag;
using ProcessHandle = TypedHandle<ProcessTag>;

// Without kControl, a process handle only names the process. It is the strongest process right:
// creating a thread in the process, writing its memory or its threads' registers, receiving its
// exceptions in-process or as a debugger, and resuming them. Each lets the holder run code as the
// process, so one right covers them all.
//
// kInspect is reading without changing: another process's memory, its threads and their registers,
// and suspending them, which is what a crash reporter or a profiler needs. Memory holds everything
// the process knows, so this is nearly as much to trust a holder with, but it cannot make the
// process do anything. It also creates a supervisor exception channel. See
// kernel/exceptions.md.
//
// kTerminate is separate because it is the opposite power: stopping code rather than adding it.
// Waiting for a process to exit needs none of these.
//
// kAttention posts events to the process's attention object (attentionPost in attention.h): an
// interrupt, a request to terminate, a hang-up, a window change, an alarm or a child that ended.
// Most end a process that has not chosen to catch or ignore them, so this is given where
// kTerminate is; it adds the chance for the process to do something else first.
//
// kSuspend stops every thread of the process until the suspension is closed (processSuspend),
// which is what a shell does to a job when Ctrl-Z is typed. It reads nothing and runs nothing.
// kInspect includes it, since reading a process's threads needs them stopped.
//
// kCharge lets pagesetCharge make the process pay for a pageset: a service passes the memory it
// holds for a client to that client this way. It reads nothing and runs nothing, but a process that
// pays for more can be ended at its page limit or chosen by the out-of-memory killer, so it is
// given only to a process trusted that far.
enum class ProcessRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kControl = 1ull << 3,
  kTerminate = 1ull << 4,
  kCharge = 1ull << 5,
  kInspect = 1ull << 6,
  kAttention = 1ull << 7,
  kSuspend = 1ull << 8,

  kAll = kDuplicate | kTransfer | kObserve | kControl | kTerminate | kCharge | kInspect |
      kAttention | kSuspend
};

template <> inline constexpr bool kIsRights<ProcessRights> = true;
template <> struct RightsOf<ProcessTag> {
  using Type = ProcessRights;
};
template <> struct ObjectTypeOf<ProcessTag> {
  static constexpr ObjectType kValue = ObjectType::kProcess;
};

// The calling process, mainly for threadCreate, which needs a way to name "this process".
inline constexpr ProcessHandle kCurrentProcess{1};

struct ThreadTag;
using ThreadHandle = TypedHandle<ThreadTag>;

// Naming a thread and starting it are separate, so a caller can prepare a thread and hand out a
// handle that cannot start it. kSetPriority moves the thread within its process's level and below,
// never above it; see threadSetPriority. kSetName sets the name it is listed by (threadSetName).
//
// kSuspend stops the thread (threadSuspend), kReadState reads a stopped thread's registers and
// kWriteState replaces them. A handle from processThread or exceptionThread carries the write right
// only for a holder with ProcessRights::kControl, since changing registers is running code as the
// process. See kernel/exceptions.md.
enum class ThreadRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kStart = 1ull << 3,
  kSetPriority = 1ull << 4,
  kSuspend = 1ull << 5,
  kReadState = 1ull << 6,
  kWriteState = 1ull << 7,
  kSetName = 1ull << 8,

  kAll = kDuplicate | kTransfer | kObserve | kStart | kSetPriority | kSuspend | kReadState |
      kWriteState | kSetName
};

template <> inline constexpr bool kIsRights<ThreadRights> = true;
template <> struct RightsOf<ThreadTag> {
  using Type = ThreadRights;
};
template <> struct ObjectTypeOf<ThreadTag> {
  static constexpr ObjectType kValue = ObjectType::kThread;
};

// The calling thread, the one reserved handle that means something different in each thread. It
// works before a thread has a control block, which is when the C library uses it to fill one in.
inline constexpr ThreadHandle kCurrentThread{2};

struct TimerTag;
using TimerHandle = TypedHandle<TimerTag>;

// Rights to the memory pressure object. The level belongs to the machine, so watching it is all a
// handle can do.
enum class PressureRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),

  kAll = kDuplicate | kTransfer | kObserve
};

struct PressureTag;
using PressureHandle = TypedHandle<PressureTag>;

template <> inline constexpr bool kIsRights<PressureRights> = true;
template <> struct RightsOf<PressureTag> {
  using Type = PressureRights;
};
template <> struct ObjectTypeOf<PressureTag> {
  static constexpr ObjectType kValue = ObjectType::kPressure;
};

// Arming and disarming are one right: both control when the timer fires. Being notified that it
// fired needs only kObserve, so a handle with just that can wait for the timer but not change it.
enum class TimerRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kSet = 1ull << 3,

  kAll = kDuplicate | kTransfer | kObserve | kSet
};

template <> inline constexpr bool kIsRights<TimerRights> = true;
template <> struct RightsOf<TimerTag> {
  using Type = TimerRights;
};
template <> struct ObjectTypeOf<TimerTag> {
  static constexpr ObjectType kValue = ObjectType::kTimer;
};

struct EventTag;
using EventHandle = TypedHandle<EventTag>;

// Rights to one end of an event pair. An end's own bits and its peer's are separate rights, so a
// process can be given an end that reports to it but cannot ring the other side, or the reverse.
// Reading an end's bits needs only kObserve, as being told they changed does.
enum class EventRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),

  // Changing this end's bits.
  kSignal = 1ull << 3,

  // Changing the peer end's bits.
  kSignalPeer = 1ull << 4,

  kAll = kDuplicate | kTransfer | kObserve | kSignal | kSignalPeer
};

template <> inline constexpr bool kIsRights<EventRights> = true;
template <> struct RightsOf<EventTag> {
  using Type = EventRights;
};
template <> struct ObjectTypeOf<EventTag> {
  static constexpr ObjectType kValue = ObjectType::kEvent;
};

struct AttentionTag;
using AttentionHandle = TypedHandle<AttentionTag>;

// A handle to the calling process's attention object (see attention.h), which only watches it:
// taking its events and choosing what they do are the process's own calls, and posting goes
// through a process handle with ProcessRights::kAttention.
enum class AttentionRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),

  kAll = kDuplicate | kTransfer | kObserve
};

template <> inline constexpr bool kIsRights<AttentionRights> = true;
template <> struct RightsOf<AttentionTag> {
  using Type = AttentionRights;
};
template <> struct ObjectTypeOf<AttentionTag> {
  static constexpr ObjectType kValue = ObjectType::kAttention;
};

struct ExceptionTag;
using ExceptionHandle = TypedHandle<ExceptionTag>;

// An exception a handler holds; see exception.h. There is no kDuplicate, so one handle decides each
// exception, and closing it passes the exception on. kResume lets exceptionResolve resume the
// thread; it comes only from a channel made through a handle with ProcessRights::kControl, and a
// holder forwarding an exception for inspection drops it with handleReplace.
enum class ExceptionRights : uint64_t {
  kNone = 0,
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kResume = 1ull << 3,

  kAll = kTransfer | kObserve | kResume
};

template <> inline constexpr bool kIsRights<ExceptionRights> = true;
template <> struct RightsOf<ExceptionTag> {
  using Type = ExceptionRights;
};
template <> struct ObjectTypeOf<ExceptionTag> {
  static constexpr ObjectType kValue = ObjectType::kException;
};

struct SuspendTag;
using SuspendHandle = TypedHandle<SuspendTag>;

// A suspension: its thread or process stays stopped while any handle to it is open, and closing
// the last is the only operation. See threadSuspend.
enum class SuspendRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),

  kAll = kDuplicate | kTransfer | kObserve
};

template <> inline constexpr bool kIsRights<SuspendRights> = true;
template <> struct RightsOf<SuspendTag> {
  using Type = SuspendRights;
};
template <> struct ObjectTypeOf<SuspendTag> {
  static constexpr ObjectType kValue = ObjectType::kSuspend;
};

struct VmarTag;
using VmarHandle = TypedHandle<VmarTag>;

// Read, write and execute are the protections memory in the reservation may use; a reservation
// carries the rights of the address space handle it was made through.
enum class VmarRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kRead = 1ull << 3,
  kWrite = 1ull << 4,
  kExecute = 1ull << 5,

  // Whether memory and mappings may be placed in it. Releasing needs no right, so a caller can
  // always give back what it took.
  kAlloc = 1ull << 6,

  kAll = kDuplicate | kTransfer | kObserve | kRead | kWrite | kExecute | kAlloc
};

template <> inline constexpr bool kIsRights<VmarRights> = true;
template <> struct RightsOf<VmarTag> {
  using Type = VmarRights;
};
template <> struct ObjectTypeOf<VmarTag> {
  static constexpr ObjectType kValue = ObjectType::kVmar;
};

// vmarReserve carries the address space handle's rights into the new reservation's handle. The two
// agree on each: read, write and execute limit memory access either way, and alloc is the same
// permission one level down.
template <> inline constexpr bool kSharesRights<AddressSpaceRights, VmarRights> = true;

struct GuestTag;
using GuestHandle = TypedHandle<GuestTag>;

// A virtual machine; see guest.h. Its memory is reached through the VMAR created with it, whose
// handle carries rights of its own.
enum class GuestRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),

  // Adding virtual processors to it.
  kCreateVcpu = 1ull << 3,

  kAll = kDuplicate | kTransfer | kObserve | kCreateVcpu
};

template <> inline constexpr bool kIsRights<GuestRights> = true;
template <> struct RightsOf<GuestTag> {
  using Type = GuestRights;
};
template <> struct ObjectTypeOf<GuestTag> {
  static constexpr ObjectType kValue = ObjectType::kGuest;
};

struct VcpuTag;
using VcpuHandle = TypedHandle<VcpuTag>;

// A virtual processor of a guest; see guest.h. A handle with only kInterrupt suits a device, which
// raises interrupts and has no business with registers.
enum class VcpuRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),

  // Running it, and making it return to whoever runs it.
  kRun = 1ull << 3,
  kInterrupt = 1ull << 4,
  kReadState = 1ull << 5,
  kWriteState = 1ull << 6,

  kAll = kDuplicate | kTransfer | kObserve | kRun | kInterrupt | kReadState | kWriteState
};

template <> inline constexpr bool kIsRights<VcpuRights> = true;
template <> struct RightsOf<VcpuTag> {
  using Type = VcpuRights;
};
template <> struct ObjectTypeOf<VcpuTag> {
  static constexpr ObjectType kValue = ObjectType::kVcpu;
};
} // namespace desktop

namespace desktop::base {

// Releases a handle, dropping its reference to the object, which is destroyed if that was the last.
// A handle that refers to nothing (already closed, or its slot reused) returns kBadFile.
//
// A reserved handle returns kInvalid: it holds no reference, so there is nothing to release.
SystemCall SystemCallError handleClose(Handle value);

// Duplicates original with a subset of its rights, or with all of them for kSameRights. Requires
// kDuplicate; requesting a right not present on original returns kAccessDenied. The typed wrapper
// is in base/handle.h. The handles are independent references to the same object. Reserved handles
// may also be duplicated into ordinary table entries that can be closed, transferred or watched.
SystemCall SystemCallError handleDuplicate(Handle original, HandleRights rights, Handle *duplicate);

// Replaces a handle with one to the same object with a subset of its rights, as duplicating and
// closing would, but in one step and without needing kDuplicate. For dropping rights before
// sending a handle, such as kRevoke from a pageset or kWrite from a channel end.
//
// `original` stops referring to anything once this succeeds, and bindings made through it are
// cancelled as closing it would. Requesting a right `original` lacks returns kAccessDenied, and a
// handle that refers to nothing kBadFile; either leaves `original` as it was. A reserved handle
// returns kInvalid, since it is not a table entry; duplicate it first. The typed wrapper is in
// base/handle.h.
SystemCall SystemCallError handleReplace(Handle original, HandleRights rights, Handle *replaced);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/handle.calls.h>
