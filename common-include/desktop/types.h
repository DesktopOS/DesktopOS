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
#define Hidden __attribute__((__visibility__("hidden")))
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

enum class Status {
  kSuccess,
  kAlreadyExists,
  kIncorrectType,
  kInvalidFormat,
  kInvalidParameter,
  kNotADirectory,
  kNotFound,
  kNotImplemented,
  kOutOfBounds,
  kOutOfMemory,
  kUnexpected,
  kUnresolvedSymbol
};

class AccessViolationException : public std::exception {
public:
  const char *what() const throw() override;
};

class AlreadyExistsException : public std::exception {
public:
  const char *what() const throw() override;
};

class DivideByZeroException : public std::exception {
public:
  const char *what() const throw() override;
};

class IncorrectTypeException : public std::exception {
public:
  const char *what() const throw() override;
};

class InvalidFormatException : public std::exception {
public:
  const char *what() const throw() override;
};

class InvalidOperationException : public std::exception {
public:
  const char *what() const throw() override;
};

class InvalidParameterException : public std::exception {
public:
  const char *what() const throw() override;
};

class NotADirectoryException : public std::exception {
public:
  const char *what() const throw() override;
};

class NotFoundException : public std::exception {
public:
  const char *what() const throw() override;
};

class NotImplementedException : public std::exception {
public:
  const char *what() const throw() override;
};

class NotReadyException : public std::exception {
public:
  const char *what() const throw() override;
};

class ReentrancyException : public std::exception {
public:
  const char *what() const throw() override;
};

class OutOfBoundsException : public std::exception {
public:
  const char *what() const throw() override;
};

class OutOfMemoryException : public std::exception {
public:
  const char *what() const throw() override;
};

class UnresolvedSymbolException : public std::exception {
public:
  const char *what() const throw() override;
};
} // namespace desktop
