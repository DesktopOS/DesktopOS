/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Muon types
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <exception>

#define Aligned(x)          __attribute__((aligned(x)))
#define NoReturn            __attribute__((noreturn))
#define Packed(x)           __attribute__((packed, aligned(x)))
#define Section(x, y)       __attribute__((section(x), aligned(y)))
#define Used                __attribute__((used))
#define Weak                __attribute__((weak))
#define WeakAlias(old, new) extern __typeof(old) new __attribute__((weak, alias(#old)))

namespace Muon
{
    struct uint128_t
    {
        uint64_t Low;
        uint64_t High;
    };

    template <typename T, size_t N>
    constexpr size_t countof(T(&)[N])
    {
        return N;
    }

    template<typename T>
    struct enable_bitmask_operators
    {
        static constexpr bool enable = false;
    };

    template<typename T> typename std::enable_if<enable_bitmask_operators<T>::enable, T>::type
    operator|(T lhs, T rhs)
    {
        typedef typename std::underlying_type<T>::type underlying;
        return static_cast<T>(static_cast<underlying>(lhs) | static_cast<underlying>(rhs));
    }

    typedef unsigned handle;

    enum CreateObjectFlags
    {
        NotPersistent = 1,
        Directory = 2
    };

    enum class CreateObjectMode
    {
        OpenOnly,
        CreateOnly,
        OpenOrCreate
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

    enum class ObjectType
    {
        Object,
        Device,
        Thread,
        Timer,
        Process,
        Driver,
        Link,
        Event,
        Semaphore,
        Mapping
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

    inline void WriteMsr(uint32_t msr_id, uint64_t msr_value)
    {
        asm volatile("wrmsr" : : "c" (msr_id), "A" (msr_value));
    }

    class AccessViolationException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class AlreadyExistsException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class DivideByZeroException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class IncorrectTypeException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class InvalidFormatException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class InvalidOperationException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class InvalidParameterException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class NotADirectoryException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class NotFoundException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class NotImplementedException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class NotReadyException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class ReentrancyException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class OutOfBoundsException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class OutOfMemoryException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };

    class UnresolvedSymbolException : public std::exception
    {
    public:
        const char *what() const throw() override;
    };
}
