/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Desktop types
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <exception>
// std::enable_if / std::underlying_type, for the bitmask operators below. Under
// C++17 libc++ pulled this in transitively via <exception>; C++23 trimmed those
// transitive includes, so it has to be named.
#include <type_traits>

#define Aligned(x) __attribute__((aligned(x)))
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

typedef unsigned handle;

enum class MemoryCache {
  kStrongUncacheable,
  kUncacheable,
  kWriteCombining,
  kWriteThrough,
  kWriteBack
};

enum class MemoryPermissions { kNoAccess, kRead, kReadWrite, kReadExecute, kReadWriteExecute };

// How much room the machine has left, as a level rather than a number.
//
// Measured against free memory plus the file cache, because the cache is memory the system can have
// back: a machine whose memory is all cache is not short of any. Here rather than beside the system
// call that reports it, so that the kernel and the programs it tells can name the same thing.
//
// What a program should do about each is a matter for the program. The levels are named for what
// they say about the machine and not for what to do, because a compositor holding scaled bitmaps
// and a file system holding a block cache should not answer the same way.
enum class MemoryPressure {
  // Room to spare. Nothing is being asked of anybody.
  kNormal,

  // The machine is beginning to work out of its cache. Anything a program is holding only because
  // it was cheaper to keep than to rebuild is worth giving back now, while giving it back is still
  // cheap.
  kWarning,

  // What is left is what the cache can give, and a program that goes on growing will start taking
  // memory from what everything else is running out of. Give back everything that can be rebuilt.
  kCritical,
};

// How a failure is reported on either side of the system call boundary. The kernel throws these and
// kernel/syscall/error.cpp turns whichever one escaped into the errno a call returns; user space
// does the same in reverse, base::raise in <base/error.h> throwing the one that errno stands for.
// So a catch clause reads the same in a driver as it does in the kernel that answers it.
//
// Export because what() is each class's key function: the vtable and the typeinfo are emitted where
// it is defined, which for user space is library/base-cpp/exception.cpp inside libbase-cpp.so. A
// catch clause compares typeinfo by address, so a program left to resolve its own copy is a program
// whose catch matches nothing. It costs the kernel nothing, which is one image and does not hide
// its symbols.

class Export AccessViolationException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export AlreadyExistsException : public std::exception {
public:
  const char *what() const throw() override;
};

// A handle that named nothing: never opened, closed already, or naming an object of another kind.
class Export BadHandleException : public std::exception {
public:
  const char *what() const throw() override;
};

// What was being waited for was taken away rather than answered, which is what closing a handle
// does to a binding made through it.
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

// The object an argument named does not exist. Distinct from BadHandleException: the name was well
// formed and there is nothing it refers to, which is what a channel whose far end has closed says.
class Export NotFoundException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export NotImplementedException : public std::exception {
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

// A wait reached the time it was given with nothing to hand back. Not NotReadyException: that says
// there was nothing there when asked, and this says the asking is over.
class Export TimedOutException : public std::exception {
public:
  const char *what() const throw() override;
};

// A failure with no better name, which is what an unrecognised errno becomes.
class Export UnexpectedException : public std::exception {
public:
  const char *what() const throw() override;
};

class Export UnresolvedSymbolException : public std::exception {
public:
  const char *what() const throw() override;
};
} // namespace desktop
