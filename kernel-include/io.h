/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Input/output subsystem
*   Desktop Kernel Core Component
**********************************************************/
#pragma once
#include <kernel.h>
#include <list>
#include <object.h>
#include <string>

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
        /// \brief Perform driver control operation.
        ///
        /// \param code     : Driver-specific operation to perform.
        /// \param value    : Driver-specific value.
        /// \param buffer   : Driver-specific buffer.
        ///
        /// \throw NotImplementedException  : The driver does not handle this request.
        ///
        /// \return Driver-specific return value.
        ///
        void* Control(unsigned code, long long value = 0, void* buffer = nullptr);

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
        typedef void* (*DeviceControlFunction)(IoRequest&, unsigned, long long, void*);
        typedef void* (*DriverControlFunction)(unsigned, long long, void*);
        typedef void (*InitializeDriverFunction)(DriverRAII);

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
        DeviceControlFunction m_deviceControl;
        DriverControlFunction m_driverControl;
        std::string m_filePath;
        QueryFunction m_query;
        ReadFunction m_read;
        WriteFunction m_write;
    };

    class Device : public Object
    {
    public:
        enum Flags
        {
            DelayInitialization = 0x80000000
        };

        struct PnPData
        {
            PnPData();

            unsigned char Bus;
            unsigned char ClassCode;
            unsigned char Device;
            unsigned short DeviceId;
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
        /// Initializes the device object and calls the driver's AddDevice routine, if present.
        ///
        /// \param driver   : Driver used by the device.
        /// \param flags    : Object initialization flags.
        /// \param pnpData  : Plug-n-play data about the device.
        ///
        Device(DriverRAII driver, int flags, const PnPData* pnpData);

        ///
        /// \brief Attach a device to the device stack.
        ///
        /// \param device   : Device to attach.
        /// \param position : Where to attach the device in the stack.
        ///
        /// \throw InvalidParameterException    : An invalid position was specified.
        /// \throw NotReadyException            : The device has not been initialized.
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
        /// \throw NotReadyException        : The device has not been initialized.
        ///
        /// \return Driver-specific return value.
        ///
        void* Control(unsigned code, long long value = 0, void* buffer = nullptr);

        ///
        /// \brief Create a device object.
        ///
        /// \param path     : Path for new device object.
        /// \param driver   : Driver to use for the device.
        /// \param flags    : Object initialization flags.
        /// \param pnpData  : Plug-n-play data about the device.
        ///
        /// \throw AlreadyExistsException       : An object with the same name already exists.
        /// \throw InvalidParameterException    : The path is empty or the driver was not specified.
        /// \throw NotADirectoryException       : The parent specified for the device is not a
        ///                                       directory.
        /// \throw NotReadyException            : The device has not been initialized.
        ///
        /// \return RAII object representing the device.
        ///
        static DeviceRAII Create(const std::string& path,
                                 DriverRAII driver,
                                 int flags = 0,
                                 const PnPData* pnpData = nullptr);

        ///
        /// \brief Initialize the device, if it has not already been initialized.
        ///
        /// Initializes the device by calling the driver's AddDevice routine if it exists, and if it
        /// has not already been called for this device.
        ///
        void Initialize();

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
        /// \throw NotReadyException        : The device has not been initialized.
        ///
        /// \return Operation-specific value.
        ///
        long long Query(void* object,
                        QueryType type,
                        void* buffer,
                        long long length,
                        long long start) override;

        
        long long Read(char* buffer, long long length, long long start = 0) override;
        long long Write(const char* buffer, long long length = -1, long long start = 0) override;

        void* m_context;
        DriverRAII m_driver;
        std::list<DeviceRAII> m_stack;

    private:
        ///
        /// \brief Construct a shared pointer to the object.
        ///
        /// \return RAII object representing the object.
        ///
        DeviceRAII MakeShared();

        bool m_initialized;
        Lock::Standard m_lock;
    };

    class Port
    {
    public:
        static unsigned char Read8(unsigned short port);
        static unsigned short Read16(unsigned short port);
        static unsigned Read32(unsigned short port);
        static void Wait();
        static void Write8(unsigned short port, unsigned char val);
        static void Write16(unsigned short port, unsigned short val);
        static void Write32(unsigned short port, unsigned val);
    };

    class Power
    {
    public:
        static void Shutdown();
    };
}