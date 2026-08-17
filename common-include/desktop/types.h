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

enum class Color {
  kBlack = 0,
  kBlue = 0x0100,
  kGreen = 0x0200,
  kCyan = 0x0300,
  kRed = 0x0400,
  kMagenta = 0x0500,
  kBrown = 0x0600,
  kWhite = 0x0700,
  kGrey = 0x0800,
  kLightBlue = 0x0900,
  kLightGreen = 0x0A00,
  kLightCyan = 0x0B00,
  kLightRed = 0x0C00,
  kLightMagenta = 0x0D00,
  kYellow = 0x0E00,
  kBrightWhite = 0x0F00
};

struct CursorPosition {
  uint32_t x;
  uint32_t y;
};

enum class MemoryCache {
  kStrongUncacheable,
  kUncacheable,
  kWriteCombining,
  kWriteThrough,
  kWriteBack
};

enum class MemoryPermissions { kNoAccess, kRead, kReadWrite, kReadExecute, kReadWriteExecute };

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
