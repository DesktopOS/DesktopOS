/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Constants
*   Desktop Kernel Core Component
**********************************************************/
#pragma once

namespace Desktop
{
    typedef unsigned handle;

    namespace CreateObjectFlags { enum Enum
    {
        NotPersistent = 1,
        Directory = 2
    };}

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