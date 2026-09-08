/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handles and the handle system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stdint.h>

// The handle types are desktop:: rather than desktop::base:: because both sides of a call name
// them, and the generated kernel handlers sit in desktop::kernel::syscall -- which does not nest
// inside desktop::base and so would not find a name declared there.
namespace desktop {

// A process-local name for a kernel object, and the argument type of a call that takes a handle of
// any kind. Only the kernel can say what one names, the value being a slot and a generation that it
// alone interprets, so nothing here reads it apart from the test for zero.
class Handle {
public:
  constexpr Handle() = default;
  constexpr explicit Handle(uint64_t value) : value_(value) {}

  // Necessary rather than sufficient. A handle that passes this may still name nothing, having been
  // closed or never opened, and that is SystemCallError::kBadFile from the call given it.
  constexpr bool isValid() const { return value_ != 0; }

  constexpr explicit operator uint64_t() const { return value_; }

  // The cast tools/syscalls.py emits on the way into an argument register, and the reason it needs
  // to know nothing about this type.
  constexpr explicit operator long() const { return static_cast<long>(value_); }

private:
  // Register width, though a handle occupies thirty-two bits of it. Narrowing on the way in would
  // discard the bits that made a wide value invalid and hand the kernel a well formed handle to act
  // on, so the truncation belongs to the handler, once it has refused what does not fit.
  uint64_t value_ = 0;
};

// A handle that names one kind of object. Tag is never defined and exists only so that two of these
// are unrelated types.
//
// Each converts to Handle, so a call taking a handle of any kind takes one of these unchanged,
// while the other direction -- and every crossing from one kind to another -- has to be written
// out. Deriving rather than wrapping is what makes that conversion free: the slice has nothing to
// lose.
template <typename Tag> class TypedHandle : public Handle {
public:
  constexpr TypedHandle() = default;
  constexpr explicit TypedHandle(uint64_t value) : Handle(value) {}
};

// Deduced from both operands rather than taking two Handles, so that handles of different kinds are
// not compared by way of the conversion each of them has to Handle. The price is that comparing a
// typed handle with a plain one casts, which is the rarer thing to want.
//
// __is_base_of rather than std::is_base_of_v so that this header costs <stdint.h> and nothing else.
// It declares the system call interface and is included by the kernel as well as by programs, and
// the builtin is what that trait is written in terms of anyway.
template <typename T>
  requires __is_base_of
(Handle, T) constexpr bool operator==(T lhs, T rhs) {
  return static_cast<uint64_t>(lhs) == static_cast<uint64_t>(rhs);
}

// What a handle is allowed to be used for. A right belongs to the handle rather than to the object
// it names, so two handles to the same object need not permit the same things: handleDuplicate is
// how a holder makes a weaker name for something it has and passes that on in place of what it
// holds.
//
// Each kind of handle has its own enumeration, declared below beside the handle type it belongs to,
// so that what a kind permits is read in one place and a bit is never interpreted against a kind it
// was not defined for. Mixing two of them does not compile.
//
// Opting in is what keeps the operators below off everything else. A rights enumeration says so
// here rather than the operators asking whether a type looks like one, because looking like one is
// exactly what an unrelated flags enumeration also does.
template <typename T> inline constexpr bool kIsRights = false;
template <typename T>
concept RightsSet = kIsRights<T>;

// Spelled out here rather than taken from the bitmask operators in desktop/types.h, which cost a
// program <type_traits> and <exception> to reach. This header is a declaration of the interface and
// costs stdint alone, which is what lets anything include it.
template <RightsSet T> constexpr T operator|(T lhs, T rhs) {
  return static_cast<T>(static_cast<uint64_t>(lhs) | static_cast<uint64_t>(rhs));
}

template <RightsSet T> constexpr T operator&(T lhs, T rhs) {
  return static_cast<T>(static_cast<uint64_t>(lhs) & static_cast<uint64_t>(rhs));
}

template <RightsSet T> constexpr T operator~(T value) {
  return static_cast<T>(~static_cast<uint64_t>(value));
}

// Whether every right in `required` is one `held` has. All of them rather than any, because a
// caller asking this is about to do something that needs each of the things it named.
template <RightsSet T> constexpr bool hasRights(T held, T required) {
  return (held & required) == required;
}

// The rights every kind of handle has, whatever it names. They sit at fixed positions and every
// enumeration below restates them from here, so that the two cannot drift apart -- and so that
// handleDuplicate, which is handed a handle without being told what kind it is, has something it
// can read.
enum class CommonRights : uint64_t {
  kNone = 0,

  // Whether handleDuplicate may make another name for what this names.
  kDuplicate = 1ull << 0,

  // Whether the handle may be given to another process. channelWrite is what asks it, of every
  // handle a message carries.
  kTransfer = 1ull << 1,

  // Whether the handle may be told, on a port, when what it names becomes ready. It is common
  // rather than each kind's own for the reason the two above are: objectWaitAsync is handed a
  // handle and is not told what it names, so the bit it reads has to sit where every kind agrees
  // it sits.
  //
  // Distinct from a right to act on what became ready. A port's kWait permits taking packets off
  // it; this permits being told there are some.
  kObserve = 1ull << 2,

  kAll = kDuplicate | kTransfer | kObserve
};

template <> inline constexpr bool kIsRights<CommonRights> = true;

// A rights set with its kind erased, which is what a handle's rights are while the kernel is
// holding them and what they are while they cross a system call. Handle is to PagesetHandle as this
// is to PagesetRights: the typed form is what anything reasoning about a particular kind uses, and
// this is the form that is written down where the kind is not known.
class HandleRights {
public:
  constexpr HandleRights() = default;

  // The cast tools/syscalls.py emits on the way out of an argument register.
  constexpr explicit HandleRights(uint64_t value) : value_(value) {}

  // Explicit in both directions. Erasing the kind is exactly what the typed enumerations exist to
  // prevent happening by accident: an implicit one here would make hasRights(pagesetRights,
  // ProcessRights::kCreateThread) compile again by way of two conversions, which is the question
  // this whole arrangement is meant to refuse.
  template <RightsSet T>
  constexpr explicit HandleRights(T value) : value_(static_cast<uint64_t>(value)) {}

  template <RightsSet T> constexpr T as() const { return static_cast<T>(value_); }

  constexpr explicit operator uint64_t() const { return value_; }

  // The cast tools/syscalls.py emits on the way into an argument register.
  constexpr explicit operator long() const { return static_cast<long>(value_); }

private:
  uint64_t value_ = 0;
};

// The kind-blind checks, and the only two there are. Whether one set contains another is the same
// question whatever the bits mean, and the two rights above are at positions every kind agrees on,
// so handleDuplicate can ask both of a handle it has not been told the kind of.
//
// Anything past that -- what a right permits rather than whether it is held -- needs the kind, and
// goes through the typed form above. Neither of these can be reached with a typed argument, because
// erasing a kind is explicit.
constexpr bool hasRights(HandleRights held, HandleRights required) {
  return (static_cast<uint64_t>(held) & static_cast<uint64_t>(required)) ==
         static_cast<uint64_t>(required);
}

constexpr bool hasRights(HandleRights held, CommonRights required) {
  return hasRights(held.as<CommonRights>(), required);
}

// Which pairs of kinds mean the same things by the bits they share. Numbering rights by meaning
// makes a crossing possible, not correct: bit two is read for an address space and create-thread
// for a process, so a mask alone would not drop what the destination has no notion of, it would
// rename it. A pair says here that it agrees, and every other pair does not compile.
template <typename From, typename To> inline constexpr bool kSharesRights = false;

// Carries the rights two kinds share from one enumeration into the other. Only the bits `To` names
// survive, so a right the destination does not have is dropped.
//
// This is the one sanctioned crossing between two kinds of rights. Anything else that wants to
// cross belongs here, beside a statement of why the two agree, rather than in a cast at the site
// that wants it.
template <RightsSet To, RightsSet From>
  requires kSharesRights<From, To>
constexpr To sharedRights(From rights) {
  return static_cast<To>(static_cast<uint64_t>(rights) & static_cast<uint64_t>(To::kAll));
}

// The rights enumeration belonging to a kind of handle, for a wrapper that is given the handle and
// has to name the rights that go with it.
template <typename Tag> struct RightsOf;

// What a handle names, as a value rather than as a type. The kinds below are compile time alone,
// which is what a program wants where it writes a handle down and the kernel wants where it takes
// one; neither helps a receiver, which is handed a number by another process and has nothing to
// compare it against. This is what crosses back with a handle that arrived in a message.
enum class ObjectType : uint32_t {
  kNone = 0,
  kAddressSpace,
  kChannel,
  kPageset,
  kPort,
  kProcess,
  kSemaphore,
  kThread,
  kTimer,
  kVmar,
  kSystem,
  kInterrupt,
  kPager,
  kPressure
};

// The kind belonging to a kind of handle, so that what a receiver was told can be checked against
// the kind it was expecting. The counterpart of RightsOf above, and declared beside it because the
// two are answered in the same block.
template <typename Tag> struct ObjectTypeOf;

// A handle as it arrives from another process, with what it names and what it permits.
//
// A receiver cannot ask either question of a handle it has been given -- handleDuplicate and
// handleClose are the only calls that take one, and neither reports anything -- so a message
// carrying sixty-four handles would otherwise be sixty-four questions with no call to ask them
// with. They come back with the handle instead, at the one point that already knows both.
//
// `reserved` is written as zero rather than left alone: what crosses here is kernel stack, and a
// field nothing fills is that stack handed to a program.
struct HandleInfo {
  Handle handle;
  HandleRights rights;
  ObjectType type;
  uint32_t reserved;
};

// The kind of object a handle names is known where the handle is written down, so a call that takes
// the wrong kind does not compile. Each kind's handle, rights and default set are declared together
// below: adding a kind is adding a block, and reading what one permits is reading a block.

// Three of those blocks also declare a reserved handle: a constant naming what the caller is
// already inside, which the kernel answers itself rather than looking up. They exist because a
// process cannot otherwise name its own process, thread or address space -- every other way to
// hold a handle comes from having created what it names, and nothing creates itself.
//
// The values are the ones a handle table can never hand out. A handle is a slot in the low sixteen
// bits and a generation in the high sixteen, and an installed handle's generation is never zero, so
// every value with a zero generation is free; which slot numbers these use is arbitrary and means
// nothing beyond telling them apart.
//
// Each carries every right, because a caller already inside one of these can do everything a handle
// to it would permit. None of them names a table entry, so none can be closed, waited on, or sent
// in a message -- a caller that means any of those duplicates the reserved handle first, and gets
// an ordinary one back.

struct AddressSpaceTag;
using AddressSpaceHandle = TypedHandle<AddressSpaceTag>;

// Read, write and execute are what a mapping placed anywhere in the address space may be reached
// with, and a reservation takes them from the handle it was made through -- so an address space
// handle without one of them is one nothing built underneath it can ever have.
enum class AddressSpaceRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kRead = 1ull << 3,
  kWrite = 1ull << 4,
  kExecute = 1ull << 5,

  // Whether addresses may be reserved in it.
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

// The address space of the calling process, which is what a program reserves and maps in when it is
// working in its own memory rather than in a process it created.
inline constexpr AddressSpaceHandle kCurrentAddressSpace{3};

struct ChannelTag;
using ChannelHandle = TypedHandle<ChannelTag>;

// Reading and writing are separate for the reason a port separates sending from waiting: an end
// carrying only one of them is what a holder hands out when the other side of a protocol is meant
// to talk in one direction. Both ends of a new channel carry everything, and handleDuplicate is
// how anything weaker is made.
//
// kTransfer is asked of every handle a message carries as well as of the end it is written to, so
// a handle without it is one that cannot leave the process however it is sent.
enum class ChannelRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kRead = 1ull << 3,
  kWrite = 1ull << 4,

  kAll = kDuplicate | kTransfer | kObserve | kRead | kWrite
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

// Read, write and execute are the protections a mapping of the pageset may ask for. vmarMap asks
// the pageset and the VMAR both, so a mapping is never stronger than the weaker of the two handles
// that placed it.
enum class PagesetRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kRead = 1ull << 3,
  kWrite = 1ull << 4,
  kExecute = 1ull << 5,

  // Whether pages may be allocated into it. Separate from kWrite because how the pages that are
  // there may be touched and whether more of them may appear are different questions, and a caller
  // is often meant to be allowed one and not the other.
  kAlloc = 1ull << 6,

  kAll = kDuplicate | kTransfer | kObserve | kRead | kWrite | kExecute | kAlloc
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

// Creating pager-backed pagesets and answering their requests are separate rights so that a
// service may hand one worker authority over pagesets that already exist without letting it mint
// new backing objects of its own.
enum class PagerRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kCreatePageset = 1ull << 3,
  kManagePageset = 1ull << 4,

  kAll = kDuplicate | kTransfer | kCreatePageset | kManagePageset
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

// Sending and waiting are separate because separating them is what a port is for. A server keeps a
// handle carrying both and hands each of its clients one carrying kSend alone, which can queue a
// packet but cannot take anyone else's off the queue.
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

// Authority over operations that act on the system as a whole rather than on an object the caller
// already names. The kernel creates exactly one all-rights handle for the initial Loader; every
// other one is a weaker duplicate the Loader chose to hand on.
//
// These rights deliberately describe operations rather than syscall numbers. The latter are
// generated build details and may move, while the authority to create a pageset over physical
// memory has the same meaning however the call table is laid out.
enum class SystemRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kCreatePhysicalPageset = 1ull << 3,
  kCreateContiguousPageset = 1ull << 4,
  kCreateInterrupt = 1ull << 5,
  kCreateScatterPageset = 1ull << 6,

  // Changing how the machine handles running out of memory. Gated where traceControl is not,
  // because this changes behaviour rather than observing it: turning compression off on a machine
  // that is short is turning off the rung above the killer.
  kSetMemoryPolicy = 1ull << 7,

  kAll = kDuplicate | kTransfer | kObserve | kCreatePhysicalPageset | kCreateContiguousPageset |
      kCreateInterrupt | kCreateScatterPageset | kSetMemoryPolicy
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

// kAck is the whole of what holding a device's interrupt lets you do beyond being told about it:
// say that the device has been quieted, so that the line may be raised again. A handle without it
// is a handle that can watch a line and never restart it, which is what a monitor would want and
// what a driver cannot work with.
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

struct ProcessTag;
using ProcessHandle = TypedHandle<ProcessTag>;

// A process handle without kCreateThread is a name for a process rather than a way into one. It is
// the strongest thing a process handle permits: a thread of a process reaches everything that
// process has, so whoever may put one there may do whatever the process may do.
//
// kTerminate is separate from it because the two are opposite kinds of power: one puts code into a
// process and the other stops it. Waiting for a process to end needs neither, since a handle that
// names a process is enough to be told when it is over.
enum class ProcessRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kCreateThread = 1ull << 3,
  kTerminate = 1ull << 4,

  kAll = kDuplicate | kTransfer | kObserve | kCreateThread | kTerminate
};

template <> inline constexpr bool kIsRights<ProcessRights> = true;
template <> struct RightsOf<ProcessTag> {
  using Type = ProcessRights;
};
template <> struct ObjectTypeOf<ProcessTag> {
  static constexpr ObjectType kValue = ObjectType::kProcess;
};

// The calling process. What it is mostly for is threadCreate, which takes the process to put a
// thread in and has no other way to say "this one".
inline constexpr ProcessHandle kCurrentProcess{1};

struct ThreadTag;
using ThreadHandle = TypedHandle<ThreadTag>;

// Separating the handle that names a thread from the one that may run it is what lets a caller
// prepare a thread and hand out a name for it that cannot start it.
enum class ThreadRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kStart = 1ull << 3,

  kAll = kDuplicate | kTransfer | kObserve | kStart
};

template <> inline constexpr bool kIsRights<ThreadRights> = true;
template <> struct RightsOf<ThreadTag> {
  using Type = ThreadRights;
};
template <> struct ObjectTypeOf<ThreadTag> {
  static constexpr ObjectType kValue = ObjectType::kThread;
};

// The calling thread, which is the one reserved handle that names something different in each
// thread that uses it. Nothing in user space has to be prepared for it to work, so it answers
// before a thread has a control block -- which is where the C library asks, to fill one in.
inline constexpr ThreadHandle kCurrentThread{2};

struct TimerTag;
using TimerHandle = TypedHandle<TimerTag>;

// Arming and disarming are one right rather than two, because they are the same authority over when
// the timer fires: a holder that may say when may say never mind.
//
// Being told that it fired is kObserve, like anything else, so a handle carrying only that is one
// that can wait for the timer without being able to move it.
// What a handle to the memory pressure level permits. There is nothing to do to it -- the level is
// the machine's and not any program's -- so watching it is the whole of what a handle is for.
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

struct VmarTag;
using VmarHandle = TypedHandle<VmarTag>;

// Read, write and execute are the protections memory placed in the reservation may be reached with,
// and a reservation carries what the address space handle it was made through carried.
enum class VmarRights : uint64_t {
  kNone = 0,
  kDuplicate = static_cast<uint64_t>(CommonRights::kDuplicate),
  kTransfer = static_cast<uint64_t>(CommonRights::kTransfer),
  kObserve = static_cast<uint64_t>(CommonRights::kObserve),
  kRead = 1ull << 3,
  kWrite = 1ull << 4,
  kExecute = 1ull << 5,

  // Whether memory and mappings may be placed in it. Releasing what is already there asks for
  // nothing, so that a caller can always give back what it took.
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

// A reservation is reached through the address space it was taken from, so vmarReserve carries the
// rights of the handle it was made through into the handle naming what it made. The two agree on
// each of them: read, write and execute are what memory in the address space may be touched with
// either way, and alloc is the same question one level down.
template <> inline constexpr bool kSharesRights<AddressSpaceRights, VmarRights> = true;
} // namespace desktop

namespace desktop::base {

// Releases a handle, dropping the reference it holds on the object it names; the object is
// destroyed if that was the last one. A handle that names nothing -- already closed, or whose slot
// has since been reused -- is kBadFile rather than a silent success.
//
// A reserved handle is kInvalid, for the same reason: it holds no reference and there is nothing to
// release, so succeeding would tell a caller it had let go of something.
SystemCall SystemCallError handleClose(Handle value);

// Makes another handle naming what `original` names, carrying `rights`.
//
// The original must have kDuplicate, and `rights` must be rights the original has: a handle cannot
// be the source of one stronger than itself, which is what makes narrowing the only direction
// rights travel and lets a holder hand on less than it has. Asking for exactly what the original
// carries is an ordinary duplicate and is allowed; asking for anything it does not carry is
// kAccess.
//
// Both the handle and the rights arrive with their kind erased, because what crosses a system call
// is a pair of numbers. base/handle.h has the typed form, which is what a program should reach for:
// it names the rights enumeration belonging to the handle it was given and hands back a handle of
// the same kind.
//
// The two handles are independent names for one object. Closing either leaves the other, and the
// object goes when the last of them does.
//
// A reserved handle may be duplicated, and this is the only way to turn one into a handle that can
// be closed, sent or waited on. What comes back is an ordinary one: it names the same object, but
// it occupies a table slot and outlives nothing the reserved value depended on.
SystemCall SystemCallError handleDuplicate(Handle original, HandleRights rights, Handle *duplicate);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
