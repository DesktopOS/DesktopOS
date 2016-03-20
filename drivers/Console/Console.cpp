/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Console driver
*   Muon Core Driver
**********************************************************/
#include <cstdint>
#include <muon/debug.h>
#include <muon/io.h>
#include <muon/object.h>
#include <muon/types.h>
using namespace Muon::Kernel;


namespace Muon::Drivers {

class Console : public Object
{
public:
    Console();
    uint64_t Read(void *buffer, uint64_t length, uint64_t start = 0) override;
    void SetAttribute(const std::string &name,
                      const void *buffer,
                      size_t length,
                      AttributeFlags flags) override;

    uint64_t Write(const void *buffer, uint64_t length, uint64_t start = 0) override;

private:
    void ClearScreen();
    void HandleControlCharacters(bool handle);
    void SetBackgroundColor(Color backColor);
    void SetColor(Color backColor);
    void SetCursorPosition(unsigned x, unsigned y);
    void WriteChar(char chr);

    unsigned m_defaultBackColor;
    Color m_defaultColor;
    unsigned short *m_frameBuffer;
    bool m_handleControl;
    int m_x;
    int m_y;
};


Console::Console()
    : Object("/System/Devices/Console", CreateObjectFlags::Persistent),
    m_defaultBackColor(static_cast<unsigned>(Color::Black) << 4), m_defaultColor(Color::White),
    m_frameBuffer(reinterpret_cast<unsigned short *>(0xffffffff800b8000)), m_handleControl(true),
    m_x(0), m_y(0)
{
    ClearScreen();
}


void Console::ClearScreen()
{
    SetBackgroundColor(Color::Black);
    SetColor(Color::White);

    unsigned short filler = static_cast<unsigned short>(' ') | m_defaultBackColor;
    for (int i = 0; i < 2000; ++i)
    {
        m_frameBuffer[i] = filler;
    }

    SetCursorPosition(0, 0);
}


void Console::HandleControlCharacters(bool handle)
{
    m_handleControl = handle;
}


extern "C" Export void InitializeDriver(DriverRef driver)
{
    new Console();
}


uint64_t Console::Read(void *value, uint64_t length, uint64_t start)
{
    auto buffer = reinterpret_cast<char *>(value);
    if (start >= 2000)
    {
        buffer[0] = 0;
        return 0;
    }

    if ((start + length) >= 2000)
    {
        length = 2000 - start;
    }

    for (auto i = start; i < length; ++i)
    {
        buffer[i] = m_frameBuffer[i] & 0xFF;
    }

    return length;
}


void Console::SetAttribute(const std::string &name,
                           const void *buffer,
                           size_t length,
                           AttributeFlags flags)
{
    if (name == "BackgroundColor")
    {
        if (IsSet(flags, AttributeFlags::CreateOnly))
        {
            throw AlreadyExistsException();
        }

        if (length != sizeof(Color))
        {
            throw InvalidParameterException();
        }

        SetBackgroundColor(*reinterpret_cast<const Color *>(buffer));
    }
    else if (name == "Color")
    {
        if (IsSet(flags, AttributeFlags::CreateOnly))
        {
            throw AlreadyExistsException();
        }

        if (length != sizeof(Color))
        {
            throw InvalidParameterException();
        }

        SetColor(*reinterpret_cast<const Color *>(buffer));
    }
}


void Console::SetBackgroundColor(Color backColor)
{
    m_defaultBackColor = static_cast<unsigned>(backColor) << 4;
}


void Console::SetColor(Color color)
{
    m_defaultColor = color;
}


void Console::SetCursorPosition(unsigned x, unsigned y)
{
    if ((x > 79) || (y > 24))
    {
        throw OutOfBoundsException();
    }

    m_x = x;
    m_y = y;

    uint16_t position = y * 80 + x;

    WritePort8(0x03d4, 0xf);
    WritePort8(0x03d5, static_cast<uint8_t>(position));
    WritePort8(0x03d4, 0xe);
    WritePort8(0x03d5, static_cast<uint8_t>(position >> 8));
}


uint64_t Console::Write(const void *value, uint64_t length, uint64_t start)
{
    auto buffer = reinterpret_cast<const char *>(value);
    for (uint64_t i = start; i < (start + length); ++i)
    {
        WriteChar(buffer[i]);
    }

    return length;
}


void Console::WriteChar(char chr)
{
    auto pChar = m_frameBuffer + (m_y * 80 + m_x);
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
                ++m_x;
                *pChar = (static_cast<unsigned char>(chr) |
                          static_cast<unsigned>(m_defaultColor) |
                          static_cast<unsigned>(m_defaultBackColor));
        }
    }
    else
    {
        ++m_x;
        *pChar = (static_cast<unsigned char>(chr) |
                  static_cast<unsigned>(m_defaultColor) |
                  static_cast<unsigned>(m_defaultBackColor));
    }

    // Wrap to the next line.
    if (m_x > 79)
    {
        m_x = 0;
        ++m_y;
    }

    // Shift the screen up and clear the last line.
    if (m_y > 24)
    {
        m_y = 24;
        for (int i = 0; i < 1920; ++i)
        {
            m_frameBuffer[i] = m_frameBuffer[i+80];
        }
        for (int i = 1920; i < 2000; ++i)
        {
            m_frameBuffer[i] = ' ';
        }
    }

    SetCursorPosition(m_x, m_y);
}
}
