/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Console driver
*   Desktop Core Driver
**********************************************************/
#include <debug.h>
#include <driver.h>
#include <exceptions.h>
#include <io.h>
#include "Console.h"
using namespace Drivers;
using namespace Kernel;

//--- Driver support ---//
#define DriverDefaultClass  Console
DriverDefaultAddDevice;
DriverDefaultControl;
DriverDefaultRead;
DriverDefaultWrite;
//----------------------//


Console::Console()
    : m_defaultBackColor(static_cast<Color>(static_cast<unsigned>(Color::Black) << 4)),
    m_defaultColor(Color::White), m_frameBuffer(reinterpret_cast<unsigned short*>(0xc00b8000)),
    m_handleControl(true), m_x(0), m_y(0)
{
    ClearScreen();
}

void Drivers::InitializeDriver(Driver* driver)
{
    Device::Create("/System/Devices/Console", driver);
}

fileoffset Console::Read(IoRequest* request, char* buffer, fileoffset length, fileoffset start)
{
    IoReadNextDevice(request, buffer, length, start);

    if (start >= 2000)
    {
        buffer[0] = 0;
        return 0;
    }

    if ((start + length) >= 2000)
    {
        length = 2000 - start;
    }

    for (fileoffset i = start; i < length; i++)
    {
        buffer[i] = m_frameBuffer[i] & 0xFF;
    }

    return length;
}

void Console::SetCursorPosition(unsigned short x, unsigned short y)
{
    unsigned short pos = y * 80 + x;

    IoWritePort(0x03D4, 0xF);
    IoWritePort(0x03D5, (unsigned char)(pos & 0xFF));
    IoWritePort(0x03D4, 0xE);
    IoWritePort(0x03D5, (unsigned char)(pos >> 8 & 0xFF));
}

void Console::WriteChar(char chr)
{
    unsigned short* pChar;

    pChar = m_frameBuffer + (m_y * 80 + m_x);
    if (m_handleControl)
    {
        switch (chr)
        {
            case '\n':
                m_x = 0;
                m_y++;
                break;
            case '\r':
                m_x = 0;
                break;
            case 8:
                if (m_x == 0)
                {
                    if (m_y > 0)
                    {
                        m_y--;
                        m_x = 79;
                        *(pChar-1) = ((unsigned char)' ' | static_cast<unsigned>(m_defaultColor) | static_cast<unsigned>(m_defaultBackColor));
                    }
                }
                else
                {
                    m_x--;
                    *(pChar-1) = ((unsigned char)' ' | static_cast<unsigned>(m_defaultColor) | static_cast<unsigned>(m_defaultBackColor));
                }
                break;
            default:
                m_x++;
                *pChar = ((unsigned char)chr | static_cast<unsigned>(m_defaultColor) | static_cast<unsigned>(m_defaultBackColor));
        }
    }
    else
    {
        m_x++;
        *pChar = ((unsigned char)chr | static_cast<unsigned>(m_defaultColor) | static_cast<unsigned>(m_defaultBackColor));
    }

    if (m_x > 79)
    {
        m_x = 0;
        m_y++;
    }
    if (m_y > 24)
    {
        m_y = 24;
        for (int i=0; i<1920; i++)
            m_frameBuffer[i] = m_frameBuffer[i+80];
        for (int i=1920; i<2000; i++)
            m_frameBuffer[i] = ' ';
    }
    SetCursorPosition(m_x, m_y);
}

void Console::ClearScreen()
{
    SetBackgroundColor(Color::Black);
    SetColor(Color::White);
    unsigned short filler = (static_cast<unsigned>(m_defaultBackColor) | (unsigned short)' ');
    for (int i = 0; i < 2000; i++)
        m_frameBuffer[i] = filler;
    m_x = 0;
    m_y = 0;
    SetCursorPosition(0, 0);
}

void Console::SetBackgroundColor(Color backColor)
{
    m_defaultBackColor = (Color)(static_cast<unsigned>(backColor) << 4);
}

void Console::SetColor(Color color)
{
    m_defaultColor = color;
}

DriverExport fileoffset Console::Write(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start)
{
    if (!ioreq || !buffer || length < -1) {
        throw InvalidParameterException();
    }

    bool checkNull = false;
    if (length == -1) {
        checkNull = true;
        length = LONG_LONG_MAX;
    }

    fileoffset i;
    for (i = 0; i < length; i++)
    {
        if (!checkNull || buffer[i]) {
            WriteChar(buffer[i]);
        } else {
            goto WriteNext;
        }
    }

WriteNext:
    IoWriteNextDevice(ioreq, buffer, length, start);
    return length;
}

void Console::WriteAtPosition(char* text, int x, int y)
{
    unsigned short* pChar = m_frameBuffer + (y * 80 + x);
    for (int i = 0; ; i++)
    {
        if (text[i])
        {
            switch (text[i])
            {
                case '\n':
                    x = 0;
                    y++;
                    break;
                case '\r':
                    x = 0;
                    break;
                default:
                    x++;
                    *pChar = ((unsigned char)text[i] | static_cast<unsigned>(m_defaultColor) | static_cast<unsigned>(m_defaultBackColor));
            }
            if (x > 79)
            {
                x = 0;
                y++;
            }
            if (y > 24)
                return;
            pChar = m_frameBuffer + (y * 80 + x);
        }
        else
            return;
    }
}

void Console::HandleControlCharacters(bool handle)
{
    m_handleControl = handle;
}

DriverExport int Console::Control(IoRequest* ioreq, int code, int param1, int param2, int param3, int param4, int param5)
{
    IoControlNextDevice(ioreq, code, param1, param2, param3, param4, param5);
    switch (code)
    {
    case CONSOLE_SET_COLOR:
        SetColor((Color)param1);
        break;
    case CONSOLE_SET_BACKGROUND_COLOR:
        SetBackgroundColor((Color)param1);
        break;
    case CONSOLE_WRITE_AT_POSITION:
        WriteAtPosition((char*)param1, (int)param2, (int)param3);
        break;
    case CONSOLE_CLEAR_SCREEN:
        ClearScreen();
        break;
    case CONSOLE_WRITE_CHARACTER:
        WriteChar(param1);
        break;
    case CONSOLE_HANDLE_CONTROL_CHARACTERS:
        HandleControlCharacters(param1);
        break;
    default:
        throw NotImplementedException();
    }

    return 0;
}