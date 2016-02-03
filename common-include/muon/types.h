/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Muon types
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <cstddef>

#define Aligned(x)      __attribute__((aligned(x)))
#define NoReturn        __attribute__((noreturn))
#define Packed(x)       __attribute__((packed, aligned(x)))
#define Section(x, y)   __attribute__((section(x), aligned(y)))
#define Used            __attribute__((used))
#define Weak            __attribute__((weak))

namespace Muon
{
    template <typename T, size_t N>
    constexpr size_t countof(T(&)[N])
    {
        return N;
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
}