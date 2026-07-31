/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   IDE controller driver
 *   Desktop Core Driver
 **********************************************************/
#pragma once

namespace Drivers
{
    class Ide
    {
    public:
        enum class Command
        {
            IdentifyDevice = 0xec,
            None = 0,
            ReadSectors = 0x20
        };

        enum DeviceHead
        {
            DEV = 0x10,
            LBA = 0x40
        };

        enum Error
        {
            MED = 1,
            ABRT = 4,
            IDNF = 0x10
        };

        struct ReadRequest
        {
            char *Buffer;
            size_t BufferSize;
            unsigned NumSectors;
            unsigned StartSector;
        };

        enum class Register
        {
            AlternateStatus = 0x82,
            Command = 7,
            CylinderHigh = 5,
            CylinderLow = 4,
            Data = 0,
            DeviceControl = 0x82,
            DeviceHead = 6,
            Error = 1,
            Features = 1,
            SectorCount = 2,
            SectorNumber = 3,
            Status = 7
        };

        enum Status
        {
            ERR = 1,
            DRQ = 8,
            DRDY = 0x40,
            BSY = 0x80
        };

        Ide(Kernel::DeviceRAII device);

        ///
        /// \brief Perform device-specific operation.
        ///
        /// Supports the following operations:
        ///     ReadSectors : Perform a read operation on an IDE drive.
        ///
        /// \param request      : Information about the control request.
        /// \param operation    : Which operation to perform.
        /// \param value        : Dependent on operation.
        /// \param buffer       : Dependent on operation.
        ///
        /// \throw NotImplementedException  : The operation is not supported.
        ///
        /// \return nullptr.
        ///
        void *Control(Kernel::IoRequest &request,
                      unsigned operation,
                      long long value,
                      void *buffer);

        ///
        /// \brief Initialize driver.
        ///
        /// \param driver   : Ide driver object.
        ///
        static void InitializeDriver(Kernel::DriverRAII driver);

    private:
        ///
        /// \brief Copy characters from short to char buffer and null terminate the string.
        ///
        /// \param dest : Destination buffer.
        /// \param src  : Source buffer.
        /// \param size : Number of elements in source buffer.
        ///
        void AsciiCopy(char *dest, const unsigned short *src, int size);

        ///
        /// \brief Block if the drive is busy.
        ///
        void CheckBusy();

        ///
        /// \brief Retrieve information about drive, its presence, and create a DiskDrive object.
        ///
        /// \param drive    : Drive number.
        ///
        void IdentifyDevice(int drive);

        ///
        /// \brief Perform necessary work upon receiving an interrupt.
        ///
        void InterruptHandler();

        void Packet(int drive);

        ///
        /// \brief Read value from IDE register.
        ///
        /// \param reg  : Register from which to read.
        ///
        /// \return Value retrieved from register.
        ///
        unsigned short ReadRegister(Register reg);

        ///
        /// \brief Read data from drive.
        ///
        /// \param drive    : Drive number.
        /// \param request  : Information about the request.
        ///
        /// \throw OutOfBoundsException  : The buffer is too small.
        ///
        void ReadSectors(int drive, ReadRequest *request);

        ///
        /// \brief Send command to IDE controller.
        ///
        /// \param command  : Command to send.
        ///
        void SendCommand(Command command);

        ///
        /// \brief Primary interrupt handler.
        ///
        /// \param ide  : Ide object associated with the interrupt.
        ///
        static void StaticInterruptHandler(Ide *ide);

        ///
        /// \brief Write value to IDE register.
        ///
        /// \param reg      : Register to write.
        /// \param value    : Value to write.
        ///
        void WriteRegister(Register reg, unsigned char value);

        unsigned short *m_buffer;
        Kernel::EventRAII m_busy;
        unsigned short m_controlPort;
        Command m_currentOperation;
        unsigned short m_dataPort;
        Kernel::DeviceRAII m_device;
        static int m_hardDriveNum;
        Kernel::Lock::Standard m_lock;
        unsigned m_numSectors;
        static int m_removableDriveNum;
    };
}