/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Console driver
*   Desktop Core Driver
**********************************************************/
#pragma once

namespace Drivers
{
    class Console
    {
    public:
        enum class Color
        {
            Black = 0,
            Blue = 0x0100,
            Green = 0x0200,
            Cyan = 0x0300,
            Red = 0x0400,
            Magenta = 0x0500,
            Brown = 0x0600,
            White = 0x0700,
            Grey = 0x0800,
            LightBlue = 0x0900,
            LightGreen = 0x0A00,
            LightCyan = 0x0B00,
            LightRed = 0x0C00,
            LightMagenta = 0x0D00,
            Yellow = 0x0E00,
            BrightWhite = 0x0F00
        };

        enum class Operation
        {
            ClearScreen,
            HandleControlCharacters,
            SetBackgroundColor,
            SetColor,
            WriteAtPosition,
            WriteCharacter
        };

        struct WriteAtPositionContext
        {
            const char* text;
            int x;
            int y;
        };

        Console(Kernel::DeviceRAII device);

        void* Control(Kernel::IoRequest& request,
                      unsigned operation,
                      long long value,
                      void* buffer);

        ///
        /// \brief Create Console device.
        ///
        /// \param driver   : Console driver object.
        ///
        static void InitializeDriver(Kernel::DriverRAII driver);

        long long Read(Kernel::IoRequest& request,
                       char* buffer,
                       long long length,
                       long long start);

        long long Write(Kernel::IoRequest& request,
                        const char* buffer,
                        long long length,
                        long long start);

        static inline void WriteAtPosition(Kernel::DeviceRAII device,
                                           const char* text,
                                           int x,
                                           int y)
        {
            WriteAtPositionContext context;
            context.text = text;
            context.x = x;
            context.y = y;
            device->Control(static_cast<unsigned>(Operation::WriteAtPosition), 0, &context);
        }

    private:
        void SetCursorPosition(unsigned short x, unsigned short y);
        void WriteChar(char chr);
        void ClearScreen();
        void SetBackgroundColor(Color backColor);
        void SetColor(Color color);
        void WriteAtPosition(const char* text, int x, int y);
        void HandleControlCharacters(bool handle);

        Color m_defaultBackColor;
        Color m_defaultColor;
        unsigned short* m_frameBuffer;
        bool m_handleControl;
        int m_x;
        int m_y;
    };
}