/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Console driver
*   Desktop Core Driver
**********************************************************/
#include <cstdint>
#include <driver.h>
#include <exceptions.h>
#include <io.h>
#include <console.h>
using namespace Drivers;
using namespace Kernel;

//--- Built-in driver support ---//
#define DriverDefaultClass Console
DriverDefaultAddDevice;
DriverDefaultControl;
DriverDefaultInitialize;
DriverDefaultRead;
DriverDefaultWrite;
//-------------------------------//


///
/// \brief Console device constructor.
///
/// \param device   : Device object.
///
/// Initializes the console and clears the screen.
///
Console::Console(DeviceRAII device)
    : m_defaultBackColor(static_cast<Color>(static_cast<unsigned>(Color::Black) << 4)),
    m_defaultColor(Color::White), m_frameBuffer(reinterpret_cast<unsigned short*>(0xc00b8000)),
    m_handleControl(true), m_x(0), m_y(0)
{
    ClearScreen();
}

///
/// \brief Clear the screen.
///
void Console::ClearScreen()
{
    SetBackgroundColor(Color::Black);
    SetColor(Color::White);

    unsigned short filler = static_cast<unsigned short>(' ') |
                            static_cast<unsigned>(m_defaultBackColor);

    for (int i = 0; i < 2000; i++)
    {
        m_frameBuffer[i] = filler;
    }

    m_x = 0;
    m_y = 0;
    SetCursorPosition(0, 0);
}

///
/// \brief Perform device-specific operation.
///
/// Supports the following operations:
///     ClearScreen             : Clear the screen.
///     HandleControlCharacters : Set handling for control characters.
///     SetBackgroundColor      : Set the background color for future writes.
///     SetColor                : Set the foreground color for future writes.
///     WriteAtPosition         : Write text at the specified screen position.
///     WriteCharacter          : Write a single character to the screen.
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
void* Console::Control(IoRequest& request, unsigned operation, long long value, void* buffer)
{
    switch (operation)
    {
    case static_cast<unsigned>(Operation::SetColor):
        SetColor(static_cast<Color>(value));
        break;
    case static_cast<unsigned>(Operation::SetBackgroundColor):
        SetBackgroundColor(static_cast<Color>(value));
        break;
    case static_cast<unsigned>(Operation::WriteAtPosition):
        {
            auto context = reinterpret_cast<WriteAtPositionContext*>(buffer);
            WriteAtPosition(context->text, context->x, context->y);
            break;
        }
    case static_cast<unsigned>(Operation::ClearScreen):
        ClearScreen();
        break;
    case static_cast<unsigned>(Operation::WriteCharacter):
        WriteChar(value);
        break;
    case static_cast<unsigned>(Operation::HandleControlCharacters):
        HandleControlCharacters(value);
        break;
    default:
        throw NotImplementedException();
    }

    return nullptr;
}

///
/// \brief Set control character handling.
///
/// \param handle   : true if control characters should perform their
///                   associated actions, false if they should be printed.
///
void Console::HandleControlCharacters(bool handle)
{
    m_handleControl = handle;
}

///
/// \brief Driver initialization routine.
///
/// Creates an initial console device.
///
/// \param driver   : Driver object.
///
void Console::InitializeDriver(DriverRAII driver)
{
    Device::Info info;
    info.Driver = driver;
    Device::Create("/System/Devices/Console", info);
}

///
/// \brief Read from console.
///
/// Copies contents of console to a buffer.
///
/// \param request  : Information about the read request.
/// \param buffer   : Buffer to store contents.
/// \param length   : Number of characters to read.
/// \param start    : Offset from which to being reading.
///
/// \return Number of bytes read.
///
long long Console::Read(IoRequest& request, char* buffer, long long length, long long start)
{
    if (start >= 2000)
    {
        buffer[0] = 0;
        return 0;
    }

    if ((start + length) >= 2000)
    {
        length = 2000 - start;
    }

    for (long long i = start; i < length; i++)
    {
        buffer[i] = m_frameBuffer[i] & 0xFF;
    }

    return length;
}

///
/// \brief Change the background color.
///
/// Only affects text written after this function call.
///
/// \param backColor    : Background color to use.
///
void Console::SetBackgroundColor(Color backColor)
{
    m_defaultBackColor = static_cast<Color>(static_cast<unsigned>(backColor) << 4);
}

///
/// \brief Change the foreground color.
///
/// Only affects text written after this function call.
///
/// \param color    : Color to use.
///
void Console::SetColor(Color color)
{
    m_defaultColor = color;
}

///
/// \brief Set the cursor position.
///
/// \param x    : X coordinate.
/// \param y    : Y coordinate.
///
/// \throw OutOfBoundsException : The x or y coordinates were out of range.
///
void Console::SetCursorPosition(unsigned short x, unsigned short y)
{
    if ((x > 79) || (y > 24))
    {
        throw OutOfBoundsException();
    }

    unsigned short position = y * 80 + x;

    Port::Write8(0x03D4, 0xF);
    Port::Write8(0x03D5, static_cast<unsigned char>(position & 0xFF));
    Port::Write8(0x03D4, 0xE);
    Port::Write8(0x03D5, static_cast<unsigned char>((position >> 8) & 0xFF));
}

///
/// \brief Write text to the console.
///
/// \param request  : Information about the write request.
/// \param buffer   : Buffer containing data to write.
/// \param length   : Number of bytes to write, or -1 for a null-terminated string.
/// \param start    : Offset at which to begin writing; ignored.
///
/// \throw InvalidParameterException    : If length is < -1.
///
/// \return Number of bytes written.
/// 
long long Console::Write(IoRequest& request, const char* buffer, long long length, long long start)
{
    if (length < -1)
    {
        throw InvalidParameterException();
    }

    bool checkNull = false;
    if (length == -1)
    {
        checkNull = true;
        length = INT64_MAX;
    }

    long long i;
    for (i = 0; i < length; i++)
    {
        if (!checkNull || buffer[i])
        {
            WriteChar(buffer[i]);
        }
        else
        {
            break;
        }
    }

    return i;
}

///
/// \brief Write text at a specified position on the screen.
///
/// \param text : Text to write.
/// \param x    : X coordinate.
/// \param y    : Y coordinate.
///
/// \throw InvalidParameterException    : Text buffer is null.
/// \throw OutOfBoundsException         : The coordinates are out of range.
///
void Console::WriteAtPosition(const char* text, int x, int y)
{
    if (!text)
    {
        throw InvalidParameterException();
    }
    if ((x > 79) || (y > 24))
    {
        throw OutOfBoundsException();
    }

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
                    *pChar = static_cast<unsigned char>(text[i]) |
                             static_cast<unsigned>(m_defaultColor) |
                             static_cast<unsigned>(m_defaultBackColor);
            }
            if (x > 79)
            {
                x = 0;
                y++;
            }
            if (y > 24)
            {
                return;
            }

            pChar = m_frameBuffer + (y * 80 + x);
        }
        else
        {
            return;
        }
    }
}

///
/// \brief Write a character to the console.
///
/// If m_handleControl is true, characters such as \n are treated as control
/// characters.
///
/// \param chr  : Character to write.
///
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
                        *(pChar - 1) = (static_cast<unsigned char>(' ') |
                                        static_cast<unsigned>(m_defaultColor) |
                                        static_cast<unsigned>(m_defaultBackColor));
                    }
                }
                else
                {
                    m_x--;
                    *(pChar - 1) = (static_cast<unsigned char>(' ') |
                                    static_cast<unsigned>(m_defaultColor) |
                                    static_cast<unsigned>(m_defaultBackColor));
                }
                break;
            default:
                m_x++;
                *pChar = (static_cast<unsigned char>(chr) |
                          static_cast<unsigned>(m_defaultColor) |
                          static_cast<unsigned>(m_defaultBackColor));
        }
    }
    else
    {
        m_x++;
        *pChar = (static_cast<unsigned char>(chr) |
                  static_cast<unsigned>(m_defaultColor) |
                  static_cast<unsigned>(m_defaultBackColor));
    }

    // Wrap to the next line.
    if (m_x > 79)
    {
        m_x = 0;
        m_y++;
    }

    // Shift the screen up and clear the last line.
    if (m_y > 24)
    {
        m_y = 24;
        for (int i = 0; i < 1920; i++)
        {
            m_frameBuffer[i] = m_frameBuffer[i+80];
        }
        for (int i=1920; i < 2000; i++)
        {
            m_frameBuffer[i] = ' ';
        }
    }

    SetCursorPosition(m_x, m_y);
}