/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Desktop types
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <exception>
// For std::enable_if and std::underlying_type, used by the bitmask operators below.
#include <type_traits>

#define Flags(x)                                                                                   \
  template <> struct enable_bitmask_operators<x> {                                                 \
    static constexpr bool enable = true;                                                           \
  };
#define NoReturn __attribute__((noreturn))
#define Packed(x) __attribute__((packed, aligned(x)))
#define Section(x, y) __attribute__((section(x), aligned(y)))
#define Used __attribute__((used))
#define Weak __attribute__((weak))
#define WeakAlias(old, new) extern __typeof(old) new __attribute__((weak, alias(#old)))

namespace desktop {
struct uint128_t {
  uint64_t low;
  uint64_t high;
};

template <typename T> struct enable_bitmask_operators {
  static const bool kEnable = false;
};

template <typename T>
typename std::enable_if<enable_bitmask_operators<T>::enable, T>::type operator|(T lhs, T rhs) {
  typedef typename std::underlying_type<T>::type underlying;
  return static_cast<T>(static_cast<underlying>(lhs) | static_cast<underlying>(rhs));
}

template <typename T>
typename std::enable_if<enable_bitmask_operators<T>::enable, T>::type operator&(T lhs, T rhs) {
  typedef typename std::underlying_type<T>::type underlying;
  return static_cast<T>(static_cast<underlying>(lhs) & static_cast<underlying>(rhs));
}

template <typename T>
typename std::enable_if<enable_bitmask_operators<T>::enable, T>::type operator^(T lhs, T rhs) {
  typedef typename std::underlying_type<T>::type underlying;
  return static_cast<T>(static_cast<underlying>(lhs) ^ static_cast<underlying>(rhs));
}

template <typename T>
typename std::enable_if<enable_bitmask_operators<T>::enable, T>::type operator~(T lhs) {
  typedef typename std::underlying_type<T>::type underlying;
  return static_cast<T>(~static_cast<underlying>(lhs));
}

template <typename T>
typename std::enable_if<enable_bitmask_operators<T>::enable, T &>::type operator|=(T &lhs, T rhs) {
  typedef typename std::underlying_type<T>::type underlying;
  lhs = static_cast<T>(static_cast<underlying>(lhs) | static_cast<underlying>(rhs));
  return lhs;
}

template <typename T>
typename std::enable_if<enable_bitmask_operators<T>::enable, T &>::type operator&=(T &lhs, T rhs) {
  typedef typename std::underlying_type<T>::type underlying;
  lhs = static_cast<T>(static_cast<underlying>(lhs) & static_cast<underlying>(rhs));
  return lhs;
}

template <typename T>
typename std::enable_if<enable_bitmask_operators<T>::enable, T &>::type operator^=(T &lhs, T rhs) {
  typedef typename std::underlying_type<T>::type underlying;
  lhs = static_cast<T>(static_cast<underlying>(lhs) ^ static_cast<underlying>(rhs));
  return lhs;
}

template <typename T, typename = std::enable_if_t<enable_bitmask_operators<T>::enable>>
bool isSet(T lhs, T rhs) {
  typedef typename std::underlying_type<T>::type underlying;
  return (static_cast<underlying>(lhs) & static_cast<underlying>(rhs)) ==
         static_cast<underlying>(rhs);
}

template <typename T, typename = std::enable_if_t<enable_bitmask_operators<T>::enable>>
bool isSetAny(T lhs, T rhs) {
  typedef typename std::underlying_type<T>::type underlying;
  return (static_cast<underlying>(lhs) & static_cast<underlying>(rhs)) != 0;
}

typedef uint64_t handle;

enum class MemoryCache {
  kStrongUncacheable,
  kUncacheable,
  kWriteCombining,
  kWriteThrough,
  kWriteBack
};

enum class MemoryPermissions { kNoAccess, kRead, kReadWrite, kReadExecute, kReadWriteExecute };

// Memory pressure as a level rather than a number.
//
// Measured against free memory plus the file cache, since the cache can be reclaimed: a machine
// whose memory is all cache is not short. Defined here so the kernel and programs share the type.
//
// Levels describe the machine, not a response: a compositor holding scaled bitmaps and a file
// system holding a block cache should react differently.
enum class MemoryPressure {
  // Plenty of free memory.
  kNormal,

  // The machine is starting to use its cache. Release anything kept only because it was cheaper
  // than rebuilding, while that is still cheap.
  kWarning,

  // Only the cache is left, and growing further takes memory everything else needs. Release
  // everything that can be rebuilt.
  kCritical,
};

// Exceptions used on both sides of the system call boundary. The kernel throws these and
// kernel/syscall/error.cpp converts an escaping one into the call's errno; user space does the
// reverse, with base::raise in <base/error.h> throwing the exception for an errno. So catch clauses
// read the same in drivers and in the kernel.
//
// Export because what() is each class's key function: the vtable and typeinfo are emitted where it
// is defined, which in user space is library/base-cpp/exception.cpp in libbase-cpp.so. Catch
// clauses compare typeinfo by address, so a program with its own copy would match nothing. No cost
// to the kernel, which is one image.

// How a processor enters an idle state. See systemIdleStates.
enum class IdleEntry : uint32_t {
  // HLT on x86-64. Ends at the next interrupt; the time spent is not measured.
  kHalt = 0,

  // MONITOR and MWAIT on x86-64, with `address` as the MWAIT hint and interrupts as break events.
  kMwait = 1,

  // A byte read from I/O port `address`, which the chipset turns into the state: ACPI's SystemIO
  // entries in _CST.
  kIoRead = 2,

  // WFI on aarch64, which the kernel has states of its own for and no program gives it. `address`
  // is zero to stop the processor's clock and one to turn its power off.
  kWait = 3,
};

// The most idle states a processor can be given, and so the length of the per-state figures in
// SystemProcessorInfo.
inline constexpr size_t kMaxIdleStates = 4;

// One state a processor may idle in. See systemIdleStates.
struct IdleState {
  IdleEntry entry;

  // The MWAIT hint or I/O port, as `entry` says.
  uint32_t address;

  // Worst-case microseconds from a wakeup to the processor running again, as _CST states it.
  uint32_t exitLatency;
};

// The most performance states a processor can be given, and so the length of the per-state figures
// in SystemProcessorInfo.
inline constexpr size_t kMaxPerformanceStates = 16;

// Reported for a processor that was given no performance states.
inline constexpr uint32_t kNoPerformanceState = ~uint32_t{0};

// One frequency a processor can run at, as ACPI's _PSS describes it. See systemPerformanceStates.
struct PerformanceState {
  // Core frequency in MHz, and typical power in mW (zero if the firmware gives none).
  uint32_t frequency;
  uint32_t power;

  // The value written to the control register to select this state.
  uint64_t control;
};

// How processors trade speed for power, from fastest to most frugal. See
// systemPerformancePreference.
enum class PerformancePreference : uint32_t {
  kPerformance = 0,
  kBalancedPerformance = 1,
  kBalancedEfficiency = 2,
  kEfficiency = 3,
};

// A pointer that names memory the caller cannot read or write.
class Export AccessViolationException : public std::exception {
public:
  const char *what() const throw() override;
};

// The handle lacks a right the operation needs, or the caller a privilege.
class Export AccessDeniedException : public std::exception {
public:
  const char *what() const throw() override;
};

// What the operation would undo has already happened, as when cancelling a deadline that passed.
class Export AlreadyException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export AlreadyExistsException : public std::exception {
public:
  const char *what() const throw() override;
};

// A handle that refers to nothing: never opened, already closed, or of another kind.
class Export BadHandleException : public std::exception {
public:
  const char *what() const throw() override;
};

// The result did not fit the buffer given, and nothing was taken.
class Export BufferTooSmallException : public std::exception {
public:
  const char *what() const throw() override;
};

// The operation is already under way and cannot be started again until it finishes.
class Export BusyException : public std::exception {
public:
  const char *what() const throw() override;
};

// The wait was cancelled rather than satisfied, as when a handle's binding is released by closing
// the handle.
class Export CanceledException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export DivideByZeroException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export InvalidFormatException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export InvalidOperationException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export InvalidParameterException : public std::exception {
public:
  const char *what() const throw() override;
};

// The named object does not exist. Unlike BadHandleException, the name was valid but refers to
// nothing.
class Export NotFoundException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export NotImplementedException : public std::exception {
public:
  const char *what() const throw() override;
};

// The other end of a channel or event pair is gone.
class Export PeerClosedException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export NotReadyException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export ReentrancyException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export OutOfBoundsException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export OutOfMemoryException : public std::exception {
public:
  const char *what() const throw() override;
};

// A wait timed out. Unlike NotReadyException (nothing was available when asked), this means the
// wait is over.
class Export TimedOutException : public std::exception {
public:
  const char *what() const throw() override;
};

// A failure with no more specific type, such as an unrecognized errno.
class Export UnexpectedException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export UnresolvedSymbolException : public std::exception {
public:
  const char *what() const throw() override;
};
} // namespace desktop
