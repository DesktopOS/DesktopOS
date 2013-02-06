/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   PCI bus driver
*   Desktop Core Driver
**********************************************************/
#pragma once
#include <kernel.h>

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

        class Device
        {
        public:
            ///
            /// \brief Initialize PCI device representation.
            ///
            /// \param bus      : Bus number.
            /// \param device   : Device number.
            /// \param function : Function number.
            ///
            Device(unsigned char bus, unsigned char device, unsigned char function);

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
            unsigned char m_bus;
            unsigned char m_classCode;
            unsigned char m_device;
            unsigned short m_deviceId;
            unsigned char m_function;
            Kernel::Lock::Token m_lock;
            unsigned char m_progIf;
            unsigned char m_revisionId;
            unsigned char m_subclass;
            unsigned short m_vendorId;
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
    };
}