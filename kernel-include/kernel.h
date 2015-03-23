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

namespace Kernel
{
    class Event;
    class Mutex;
    class Thread;
    typedef std::shared_ptr<Mutex> MutexRAII;
    typedef std::shared_ptr<Thread> ThreadRAII;

    typedef void (*ThreadFunction)(void*);

    class DisabledInterruptsRegion
    {
    public:
        /**
         * Disable interrupts.
         */
        DisabledInterruptsRegion();

        /**
         * Reset to the interrupt state when the object was instantiated.
         */
        ~DisabledInterruptsRegion();

        DisabledInterruptsRegion(const DisabledInterruptsRegion&) = delete;
        DisabledInterruptsRegion& operator=(const DisabledInterruptsRegion&) = delete;

    private:
        bool m_enabled;
    };

    class ExceptionHandlers
    {
    private:
        ///
        /// \brief Breakpoint exception handler.
        ///
        /// Called as a result of a software breakpoint instruction. No action is
        /// currently performed.
        ///
        void Breakpoint();

        ///
        /// \brief Divide by zero exception handler.
        ///
        /// \throw DivideByZeroException    : Always thrown.
        ///
        void DivideByZero();

        ///
        /// \brief Fatal error exception handler.
        ///
        /// Called as a result of an unrecoverable fault. Initiates a kernel panic.
        ///
        /// \return Does not return.
        ///
        void Fatal();

        ///
        /// \brief Invalid operation exception handler.
        ///
        /// Called when an invalid operation or instruction takes place.
        ///
        /// \throw InvalidOperationException    : Always thrown.
        ///
        void InvalidOperation();
    };

    class Interrupts
    {
    public:
        /**
         * Disable interrupts.
         *
         * @return true if interrupts were enabled, false otherwise.
         */
        static bool Disable();

        /**
         * Enable interrupts.
         */
        static void Enable();

        ///
        /// \brief Determine whether interrupts are currently enabled or disabled.
        ///
        /// \return true if interrupts are enabled, false if disabled.
        ///
        static bool GetStatus();

        ///
        /// \brief Initialize interrupt handling structures.
        ///
        static void Initialize();

        ///
        /// \brief Register a handler to be called in response to an interrupt.
        ///
        /// \param number   : IRQ number to handle.
        /// \param handler  : Interrupt handler.
        /// \param context  : Context to be passed to handler.
        ///
        /// \throw InvalidParameterException    : A handler was not specified.
        /// \throw OutOfBoundsException         : Interrupt number is out of range.
        ///
        static void Register(int number, ThreadFunction handler, void* context = nullptr);

    private:
        static volatile int m_disableCount;
    };

    class Lock
    {
    public:
        class Standard
        {
            friend class Lock;

        public:
            ///
            /// \brief Construct a reentrant lock.
            ///
            Standard();

            ///
            /// \brief Destruct a reentrant lock.
            ///
            ~Standard();

        private:
            long m_count;
            MutexRAII m_mutex;
            Thread* m_owner;
        } PackedStruct;

        class NonReentrant : public Standard
        {
        };

        class ReaderWriter
        {
            friend class Lock;

        private:
            Event* m_event;
            long m_exclusiveCount;
            Thread* m_owner;
            long m_sharedCount;
        } PackedStruct;

        static void AcquireExclusive(ReaderWriter &token);

        static void AcquireShared(ReaderWriter &token);

        static void Release(ReaderWriter &token);

        ///
        /// \brief Acquire a non-reentrant lock.
        ///
        /// \param token    : Non-reentrant lock to acquire.
        ///
        /// \throw ReentrancyException  : An acquired lock was re-acquired by the same thread.
        ///
        Lock(NonReentrant& token);

        ///
        /// \brief Acquire a reentrant lock.
        ///
        /// \param token    : Reentrant lock to acquire.
        ///
        Lock(Standard& token);

        ///
        /// \brief Release an acquired lock.
        ///
        ~Lock();

        Lock(const Lock&) = delete;
        Lock& operator=(const Lock&) = delete;

    private:
        Standard* m_token;
    };

    ///
    /// \brief No-op function to be used for setting breakpoints.
    ///
    extern "C" void Breakpoint();

#ifdef DBG
    #define DbgPrintf(...)	Kernel::DebugPrintf(__FILE__, __LINE__, __VA_ARGS__);
#else
    #define DbgPrintf(...)
#endif

    ///
    /// \brief Initialize serial debugging.
    ///
    void DebugInit();

    ///
    /// \brief Log a message via serial debugging.
    ///
    /// \param filename : Name of source file generating the message.
    /// \param line     : Line number of source file generating the message.
    /// \param message  : Printf-formatted message to log.
    /// \param ...      : Var-args associated with message.
    ///
    extern "C" void DebugPrintf(const char* filename, int line, const char* message, ...);

    ///
    /// \brief Initiate a kernel panic.
    ///
    /// Displays a red screen with an error message, and halts the system.
    ///
    /// \param message  : Message to display.
    ///
    /// \return Does not return.
    ///
    void Panic(const char* message) NoReturn;

    ///
    /// \brief Write a character to the serial port.
    ///
    /// \param c    : Character to write.
    ///
    void SerialWrite(char c);
}