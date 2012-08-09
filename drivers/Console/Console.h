/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Console driver
*   Desktop Core Driver
**********************************************************/
#pragma once
#include <io.h>

namespace Drivers
{
    DriverExport void InitializeDriver(Kernel::Driver* driver);

    class Console
    {
    public:
        Console();

        void* AddDevice(Kernel::Device* device);

        int Control(Kernel::IoRequest* request,
                    int code,
                    int param1,
                    int param2,
                    int param3,
                    int param4,
                    int param5);

        fileoffset Read(Kernel::IoRequest* request,
                        char* buffer,
                        fileoffset length,
                        fileoffset start);

        fileoffset Write(Kernel::IoRequest* request,
                         const char* buffer,
                         fileoffset length,
                         fileoffset start);

    private:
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

        void SetCursorPosition(unsigned short x, unsigned short y);
        void WriteChar(char chr);
        void ClearScreen();
        void SetBackgroundColor(Color backColor);
        void SetColor(Color color);
        void WriteAtPosition(char* text, int x, int y);
        void HandleControlCharacters(bool handle);

        Color m_defaultBackColor;
        Color m_defaultColor;
        Kernel::Driver* m_driver;
        unsigned short* m_frameBuffer;
        bool m_handleControl;
        int m_x;
        int m_y;
    };
}