/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   PCI bus driver
*   Desktop Core Driver
**********************************************************/
#pragma once
#include <kernel.h>
#include <io.h>

namespace Drivers
{
    class Pci
    {
    public:
        enum class Class : unsigned char
        {
            Legacy = 0,
            MassStorageController = 1
        };

        enum class Type
        {
            FloppyDiskController,
            IdeController,
            IpiController,
            OtherMassStorageController,
            RaidController,
            ScsiController,
            Unknown,
            Vga
        };

        ///
        /// \brief Enumerate PCI bus and create device objects for each device on the bus.
        ///
        /// \param device   : Pci device object.
        ///
        Pci(Kernel::DeviceRAII device);

        ///
        /// \brief Create Pci device.
        ///
        /// \param driver   : Pci driver object.
        ///
        static void InitializeDriver(Kernel::DriverRAII driver);

        class BusDevice
        {
        public:
            ///
            /// \brief Initialize PCI device representation.
            ///
            /// \param bus      : Bus number.
            /// \param device   : Device number.
            /// \param function : Function number.
            ///
            BusDevice(unsigned char bus, unsigned char device, unsigned char function);

            ///
            /// \brief Retrieve class.
            ///
            /// \return Class.
            ///
            Class GetClass();

            ///
            /// \brief Retrieve class code.
            ///
            /// \return Class code.
            ///
            unsigned char GetClassCode();

            ///
            /// \brief Retrieve device ID.
            ///
            /// \return Device ID.
            ///
            unsigned short GetDeviceId();

            ///
            /// \brief Retrieve interrupt line.
            ///
            /// \return Interrupt line.
            ///
            unsigned char GetInterruptLine();

            ///
            /// \brief Retrieve interrupt pin.
            ///
            /// \return Interrupt pin.
            ///
            unsigned char GetInterruptPin();

            ///
            /// \brief Retrieve max latency.
            ///
            /// \return Max latency.
            ///
            unsigned char GetMaxLatency();

            const Kernel::Device::Info& GetDeviceInfo();

            ///
            /// \brief Retrieve prog IF.
            ///
            /// \return Prog IF.
            ///
            unsigned char GetProgIf();

            ///
            /// \brief Retrieve revision ID.
            ///
            /// \return Revision ID.
            ///
            unsigned char GetRevisionId();

            ///
            /// \brief Retrieve subclass.
            ///
            /// \return Subclass.
            ///
            unsigned char GetSubclass();

            ///
            /// \brief Retrieve device type.
            ///
            /// \return Device type.
            ///
            Type GetType();

            ///
            /// \brief Retrieve vendor ID.
            ///
            /// \return Vendor ID.
            ///
            unsigned short GetVendorId();

            ///
            /// \brief Determine whether the specified device exists on the PCI bus.
            ///
            /// \return true if the device exists, false otherwise.
            ///
            bool IsValid();

        private:
            Kernel::Lock::Standard m_lock;
            Kernel::Device::Info m_deviceInfo;
        };

        ///
        /// \brief Read PCI device configuration data.
        ///
        /// \param bus      : Bus number.
        /// \param device   : Device number.
        /// \param function : Function number.
        /// \param reg      : Register number.
        ///
        /// \return Data retrieved from register.
        ///
        static unsigned ReadRegister(unsigned char bus,
                                     unsigned char device,
                                     unsigned char function,
                                     unsigned char reg);

        ///
        /// \brief Write PCI device configuration data.
        ///
        /// \param bus      : Bus number.
        /// \param device   : Device number.
        /// \param function : Function number.
        /// \param reg      : Register number.
        /// \param value    : Data to write to register.
        ///
        static void WriteRegister(unsigned char bus,
                                  unsigned char device,
                                  unsigned char function,
                                  unsigned char reg,
                                  unsigned value);
    };
}