/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Input/output subsystem
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <json/reader.h>
#include <kernel.h>
#include <list>
#include <object.h>
#include <process.h>
#include <string>
#include <sync.h>

namespace Kernel
{
    class Device;
    class Driver;

    typedef std::shared_ptr<Device> DeviceRAII;
    typedef std::shared_ptr<Driver> DriverRAII;

    class IoRequest
    {
    public:
        enum Flags
        {
            Required = 1
        };

        ///
        /// \brief Pass a Control request down the device stack.
        ///
        /// \param code     : Driver-specific operation to perform.
        /// \param value    : Driver-specific value.
        /// \param buffer   : Driver-specific buffer.
        /// \param flags    : Request flags.
        ///
        /// \throw NotImplementedException  : The Required flag is set and no driver was available
        ///                                   to handle the request.
        ///
        /// \return Driver-specific return value.
        ///
        void* ControlNext(unsigned code,
                          long long value = 0,
                          void* buffer = nullptr,
                          int flags = 0);

        void* Context;
        DeviceRAII CurrentDevice;
        std::list<DeviceRAII>::iterator DeviceIterator;
        Device* PrimaryDevice;
    };

    class Driver : public Object
    {
        friend class Device;
        friend class DriverDatabase;
        friend class IoRequest;

    public:
        ///
        /// \brief Initialize driver object.
        ///
        /// Loads the driver, performs dynamic linking, and calls driver initialization routines.
        ///
        /// \param name     : Path to driver binary (or name for boot drivers).
        /// \param flags    : Object initialization flags.
        /// \param address  : Address of already-loaded driver (for boot drivers).
        ///
        /// \throw UnresolvedSymbolException    : The driver does not export the _init or
        ///                                       InitializeDriver functions.
        ///
        Driver(const std::string& name, int flags = 0, void* address = nullptr);

        ///
        /// \brief Load and initialize a driver.
        ///
        /// Loads the driver, performs dynamic linking, and calls driver initialization routines.
        ///
        /// \param name     : Path to driver binary (or name for boot drivers).
        /// \param flags    : Object initialization flags.
        /// \param address  : Address of already-loaded driver (for boot drivers).
        ///
        /// \throw AlreadyExistsException       : A driver by the same name has already been loaded.
        /// \throw InvalidParameterException    : The name parameter is empty.
        ///
        /// \return RAII object representing the driver.
        ///
        static DriverRAII Create(const std::string& name, int flags = 0, void* start = nullptr);

    private:
        typedef void (*_InitFunction)();
        typedef void* (*AddDeviceFunction)(DeviceRAII);
        typedef void* (*ControlFunction)(IoRequest&, unsigned, long long, void*);
        typedef void (*InitializeDriverFunction)(DriverRAII);
        typedef void* (*NotifyFunction)(DeviceRAII);

        typedef long long (*QueryFunction)(IoRequest&,
                                           void*,
                                           QueryType,
                                           void*,
                                           long long,
                                           long long);

        typedef long long (*ReadFunction)(IoRequest&, char*, long long, long long);
        typedef long long (*WriteFunction)(IoRequest&, const char*, long long, long long);

        ///
        /// \brief Load and initialize the driver.
        ///
        void Initialize();

        ///
        /// \brief Construct a shared pointer to the object.
        ///
        /// \return RAII object representing the object.
        ///
        DriverRAII MakeShared();

        AddDeviceFunction m_addDevice;
        void* m_address;
        ControlFunction m_control;
        std::string m_filePath;
        NotifyFunction m_notify;
        QueryFunction m_query;
        ReadFunction m_read;
        WriteFunction m_write;
    };

    class Device : public Object
    {
        friend class DriverDatabase;

    public:
        enum Flags
        {
            DelayInitialization = 0x80000000
        };

        struct Info
        {
            ///
            /// \brief Initialize device information structure.
            ///
            Info();

            unsigned char Bus;
            unsigned char ClassCode;
            unsigned char Device;
            unsigned short DeviceId;
            DriverRAII Driver;
            std::string FullId;
            unsigned char Function;
            unsigned char InterruptLine;
            unsigned char ProgIf;
            unsigned char RevisionId;
            unsigned char Subclass;
            unsigned short VendorId;
        };

        enum class Position
        {
            Bottom,
            Top
        };

        ///
        /// \brief Initialize device object.
        ///
        /// \param info     : Information about the device.
        /// \param flags    : Object initialization flags.
        ///
        Device(const Info& info, int flags = 0);

        ///
        /// \brief Attach a device to the device stack.
        ///
        /// \param device   : Device to attach.
        /// \param position : Where to attach the device in the stack.
        ///
        /// \throw InvalidParameterException    : An invalid position was specified.
        ///
        void Attach(DeviceRAII device, Position position);

        ///
        /// \brief Perform device control operation.
        ///
        /// \param code     : Driver-specific operation to perform.
        /// \param value    : Driver-specific value.
        /// \param buffer   : Driver-specific buffer.
        ///
        /// \throw NotImplementedException  : No driver on the device stack handles this request.
        ///
        /// \return Driver-specific return value.
        ///
        void* Control(unsigned code, long long value = 0, void* buffer = nullptr);

        ///
        /// \brief Create a device object.
        ///
        /// \param path     : Path for new device object.
        /// \param info     : Information about the device.
        /// \param flags    : Object initialization flags.
        ///
        /// \throw AlreadyExistsException       : An object with the same name already exists.
        /// \throw InvalidParameterException    : The path is empty or the driver was not specified.
        /// \throw NotADirectoryException       : The parent specified for the device is not a
        ///                                       directory.
        ///
        /// \return RAII object representing the device.
        ///
        static DeviceRAII Create(const std::string& path, const Info& info, int flags = 0);

        ///
        /// \brief Initialize the device, if it has not already been initialized.
        ///
        /// Asynchronously finds a suitable driver for the device if one has not already been
        /// specified, and calls the driver's AddDevice routine.
        ///
        /// \param wait : Whether to wait for initialization to complete.
        ///
        void Initialize(bool wait = false);

        ///
        /// \brief Send a query request.
        ///
        /// \param object   : Object on which to operate.
        /// \param type     : Operation to perform.
        /// \param buffer   : Operation-specific data.
        /// \param length   : Number of bytes to read or write.
        /// \param start    : Offset at which to begin reading or writing.
        ///
        /// \throw NotImplementedException  : No driver on the device stack handles this request.
        ///
        /// \return Operation-specific value.
        ///
        long long Query(void* object,
                        QueryType type,
                        void* buffer,
                        long long length,
                        long long start) override;

        ///
        /// \brief Send a read request.
        ///
        /// \param request  : Information about the request.
        /// \param buffer   : Buffer into which data is read.
        /// \param length   : Number of bytes to read.
        /// \param start    : Offset from which to begin reading.
        ///
        /// \throw NotImplementedException  : No driver on the device stack handles this request.
        ///
        /// \return Number of bytes read.
        ///
        long long Read(char* buffer, long long length, long long start = 0) override;

        ///
        /// \brief Send a write request.
        ///
        /// \param request  : Information about the request.
        /// \param buffer   : Data to write.
        /// \param length   : Number of bytes to write, or -1 to write until null terminator.
        /// \param start    : Offset at which to begin writing.
        ///
        /// \throw NotImplementedException  : No driver on the device stack handles this request.
        ///
        /// \return Number of bytes written.
        ///
        long long Write(const char* buffer, long long length = -1, long long start = 0) override;

        void* m_context;
        Info m_info;
        std::list<DeviceRAII> m_stack;

    private:
        ///
        /// \brief Perform device initialization.
        ///
        void DoInitialization();

        ///
        /// \brief Initial thread procedure for device initialization.
        ///
        /// \param context  : Device object.
        ///
        static void InitializationThread(void* context);

        ///
        /// \brief Construct a shared pointer to the object.
        ///
        /// \return RAII object representing the object.
        ///
        DeviceRAII MakeShared();

        ThreadRAII m_initThread;
        EventRAII m_initialized;
        Lock::Standard m_lock;
    };

    class DriverDatabase
    {
    public:
        ///
        /// \brief Attempt to find a suitable driver for the device.
        ///
        /// If a driver is found, it is opened and a reference is stored in the info structure.
        ///
        /// \param info : Identification information for the device.
        ///
        static void FindMatchingDriver(Device::Info& info);

        ///
        /// \brief Notify drivers that a device has been created.
        ///
        /// \param device   : Device triggering the notification.
        ///
        static void NotifyDrivers(DeviceRAII device);

        ///
        /// \brief Parse driver configuration JSON file.
        ///
        /// \param configuration    : Contents of configuration file.
        ///
        static void ParseConfiguration(const char* configuration);

    private:
        static json::Object* m_bootDrivers;
    };

    class Port
    {
    public:
        ///
        /// \brief Read a byte from the specified port.
        ///
        /// \param port : Port from which to read.
        ///
        /// \return Data from port.
        ///
        static unsigned char Read8(unsigned short port);

        ///
        /// \brief Read a word from the specified port.
        ///
        /// \param port : Port from which to read.
        ///
        /// \return Data from port.
        ///
        static unsigned short Read16(unsigned short port);

        ///
        /// \brief Read a dword from the specified port.
        ///
        /// \param port : Port from which to read.
        ///
        /// \return Data from port.
        ///
        static unsigned Read32(unsigned short port);

        ///
        /// \brief Perform a short delay for devices that require it.
        ///
        static void Wait();

        ///
        /// \brief Write a byte to the specified port.
        ///
        /// \param port : Port to which to write.
        /// \param val  : Data to write.
        ///
        static void Write8(unsigned short port, unsigned char val);

        ///
        /// \brief Write a word to the specified port.
        ///
        /// \param port : Port to which to write.
        /// \param val  : Data to write.
        ///
        static void Write16(unsigned short port, unsigned short val);

        ///
        /// \brief Write a dword to the specified port.
        ///
        /// \param port : Port to which to write.
        /// \param val  : Data to write.
        ///
        static void Write32(unsigned short port, unsigned val);
    };

    class Power
    {
    public:
        ///
        /// \brief Power off the computer.
        ///
        /// \return Does not return.
        ///
        static void Shutdown();
    };
}