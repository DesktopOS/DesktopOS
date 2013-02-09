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
    class Mutex;
    class Thread;
    typedef std::shared_ptr<Mutex> MutexRAII;
    typedef std::shared_ptr<Thread> ThreadRAII;

    typedef void (*ThreadFunction)(void*);

    class DisabledInterruptsRegion
    {
    public:
        DisabledInterruptsRegion();
        ~DisabledInterruptsRegion();

        DisabledInterruptsRegion(const DisabledInterruptsRegion&) = delete;
        DisabledInterruptsRegion& operator=(const DisabledInterruptsRegion&) = delete;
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
        static void Register(int number, ThreadFunction handler, void* context = nullptr);

    private:
        static int m_disableCount;
    };

    class Lock
    {
    public:
        class Standard
        {
            friend class Lock;

        public:
            Standard();
            ~Standard();

        private:
            int m_count;
            MutexRAII m_mutex;
            Thread* m_owner;
        };

        class NonReentrant : public Standard
        {
        };

        Lock(NonReentrant& token);
        Lock(Standard& token);
        ~Lock();

        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;

    private:
        Standard* m_token;
    };

    bool AtomicAcquire(bool& var);
    int AtomicDecrement(int& var);
    unsigned AtomicDecrement(unsigned& var);
    int AtomicIncrement(int& var);
    unsigned AtomicIncrement(unsigned& var);
    extern "C" void Breakpoint();

#ifdef KDEBUG
    #define DbgPrintf(...)	Kernel::DebugPrintf(__FILE__, __LINE__, __VA_ARGS__);
#else
    #define DbgPrintf(...)
#endif

    void DebugInit();
    extern "C" void DebugPrintf(const char* filename, int line, const char* message, ...);
    void Panic(const char* message) NoReturn;
    void SerialWrite(char c);
}