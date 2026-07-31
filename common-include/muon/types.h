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

#define Aligned(x) __attribute__((aligned(x)))
#define Export __attribute__((visibility("default")))
#define Flags(x)                             \
    template <>                              \
    struct enable_bitmask_operators<x>       \
    {                                        \
        static constexpr bool enable = true; \
    };
#define Hidden __attribute__((__visibility__("hidden")))
#define ExportType __attribute__((__type_visibility__("default")))
#define NoReturn __attribute__((noreturn))
#define Packed(x) __attribute__((packed, aligned(x)))
#define Section(x, y) __attribute__((section(x), aligned(y)))
#define Used __attribute__((used))
#define Weak __attribute__((weak))
#define WeakAlias(old, new) extern __typeof(old) new __attribute__((weak, alias(#old)))

namespace Desktop
{
    struct uint128_t
    {
        uint64_t Low;
        uint64_t High;
    };

    template <typename T>
    struct enable_bitmask_operators
    {
        static const bool enable = false;
    };

    template <typename T>
    typename std::enable_if<enable_bitmask_operators<T>::enable, T>::type
    operator|(T lhs, T rhs)
    {
        typedef typename std::underlying_type<T>::type underlying;
        return static_cast<T>(static_cast<underlying>(lhs) | static_cast<underlying>(rhs));
    }

    template <typename T>
    typename std::enable_if<enable_bitmask_operators<T>::enable, T>::type
    operator&(T lhs, T rhs)
    {
        typedef typename std::underlying_type<T>::type underlying;
        return static_cast<T>(static_cast<underlying>(lhs) & static_cast<underlying>(rhs));
    }

    template <typename T>
    typename std::enable_if<enable_bitmask_operators<T>::enable, T>::type
    operator^(T lhs, T rhs)
    {
        typedef typename std::underlying_type<T>::type underlying;
        return static_cast<T>(static_cast<underlying>(lhs) ^ static_cast<underlying>(rhs));
    }

    template <typename T>
    typename std::enable_if<enable_bitmask_operators<T>::enable, T>::type
    operator~(T lhs)
    {
        typedef typename std::underlying_type<T>::type underlying;
        return static_cast<T>(~static_cast<underlying>(lhs));
    }

    template <typename T>
    typename std::enable_if<enable_bitmask_operators<T>::enable, T &>::type
    operator|=(T &lhs, T rhs)
    {
        typedef typename std::underlying_type<T>::type underlying;
        lhs = static_cast<T>(static_cast<underlying>(lhs) | static_cast<underlying>(rhs));
        return lhs;
    }

    template <typename T>
    typename std::enable_if<enable_bitmask_operators<T>::enable, T &>::type
    operator&=(T &lhs, T rhs)
    {
        typedef typename std::underlying_type<T>::type underlying;
        lhs = static_cast<T>(static_cast<underlying>(lhs) & static_cast<underlying>(rhs));
        return lhs;
    }

    template <typename T>
    typename std::enable_if<enable_bitmask_operators<T>::enable, T &>::type
    operator^=(T &lhs, T rhs)
    {
        typedef typename std::underlying_type<T>::type underlying;
        lhs = static_cast<T>(static_cast<underlying>(lhs) ^ static_cast<underlying>(rhs));
        return lhs;
    }

    template <typename T, typename = std::enable_if_t<enable_bitmask_operators<T>::enable>>
    bool IsSet(T lhs, T rhs)
    {
        typedef typename std::underlying_type<T>::type underlying;
        return (static_cast<underlying>(lhs) & static_cast<underlying>(rhs)) ==
               static_cast<underlying>(rhs);
    }

    template <typename T, typename = std::enable_if_t<enable_bitmask_operators<T>::enable>>
    bool IsSetAny(T lhs, T rhs)
    {
        typedef typename std::underlying_type<T>::type underlying;
        return (static_cast<underlying>(lhs) & static_cast<underlying>(rhs)) != 0;
    }

    typedef unsigned handle;

    enum class Color
    {
        Black = 0,
        Blue = 0x0100,
        Green = 0x0200,
        Cyan = 0x0300,
        Red = 0x0400,
        Magenta = 0x0500,
        Brown = 0x0600,
        White = 0x0700,
        Grey = 0x0800,
        LightBlue = 0x0900,
        LightGreen = 0x0A00,
        LightCyan = 0x0B00,
        LightRed = 0x0C00,
        LightMagenta = 0x0D00,
        Yellow = 0x0E00,
        BrightWhite = 0x0F00
    };

    struct CursorPosition
    {
        uint32_t X;
        uint32_t Y;
    };

    enum class MemoryCache
    {
        StrongUncacheable,
        Uncacheable,
        WriteCombining,
        WriteThrough,
        WriteBack
    };

    enum class MemoryPermissions
    {
        NoAccess,
        Read,
        ReadWrite,
        ReadExecute,
        ReadWriteExecute
    };

    enum class Status
    {
        Success,
        AlreadyExists,
        IncorrectType,
        InvalidFormat,
        InvalidParameter,
        NotADirectory,
        NotFound,
        NotImplemented,
        OutOfBounds,
        OutOfMemory,
        Unexpected,
        UnresolvedSymbol
    };

    class ExportType AccessViolationException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType AlreadyExistsException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType DivideByZeroException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType IncorrectTypeException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType InvalidFormatException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType InvalidOperationException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType InvalidParameterException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType NotADirectoryException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType NotFoundException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType NotImplementedException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType NotReadyException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType ReentrancyException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType OutOfBoundsException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType OutOfMemoryException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ExportType UnresolvedSymbolException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };
}
