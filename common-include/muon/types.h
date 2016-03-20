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
#define Export              __attribute__((visibility("default")))
#define Hidden              __attribute__((__visibility__("hidden")))
#define ExportType          __attribute__((__type_visibility__("default")))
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
        Persistent = 1,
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
