/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel support functions
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <runtime.h>

#define AlignStruct(x)  __attribute__((aligned(x)))
#define KernelExport    __attribute__((visibility("default")))
#define NoReturn        __attribute__((noreturn))
#define PackedStruct    __attribute__((packed))
#define KDEBUG

namespace Kernel
{
    class DisabledInterruptsRegion : private Uncopyable
    {
    public:
        DisabledInterruptsRegion();
        ~DisabledInterruptsRegion();
    };

    class ExceptionHandlers
    {
    private:
        void Breakpoint();
        void DivideByZero();
        void Fatal();
        void InvalidOperation();
    };

    class Interrupts
    {
    public:
        static bool Disable();
        static bool Enable();
        static bool GetStatus();
        static void Initialize();

    private:
        static int m_disableCount;
    };

    class Lock : private Uncopyable
    {
    public:
        class Token
        {
        public:
            Token();

        private:
            unsigned memory;
        };

        Lock(Token& token);
        ~Lock();

    private:
        Token* m_token;
    };

    void Breakpoint();

#ifdef KDEBUG
    #define DbgPrintf(...)	DebugPrintf(__FILE__, __LINE__, __VA_ARGS__);
#else
    #define DbgPrintf(...)
#endif

    void DebugInit();
    void DebugPrintf(const char* filename, int line, const char* message, ...);
    void Panic(const char* message) NoReturn;
    void SerialWrite(char c);
}