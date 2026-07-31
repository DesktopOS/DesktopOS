/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console driver
 *   Desktop Core Driver
 **********************************************************/
#include <cstdint>
#include <string>
#include <muon/debug.h>
#include <muon/io.h>
#include <muon/object.h>
#include <muon/types.h>
using namespace Desktop::Kernel;

namespace Desktop::Drivers
{

    class Console : public Object
    {
    public:
        Console();
        size_t GetAttribute(const std::string &name, void *buffer, size_t length) override;
        std::vector<std::string> GetAttributeList() override;
        uint64_t Read(void *buffer, uint64_t length, uint64_t start) override;
        void SetAttribute(const std::string &name,
                          const void *buffer,
                          size_t length,
                          AttributeFlags flags) override;

        uint64_t Write(const void *buffer, uint64_t length, uint64_t start) override;

    private:
        void ClearScreen();
        void SetBackgroundColor(Color backColor);
        void SetCursorPosition(unsigned x, unsigned y);
        void SetForegroundColor(Color backColor);
        void WriteChar(char chr);

        uint16_t m_backgroundColor;
        Color m_foregroundColor;
        uint16_t *m_frameBuffer;
        unsigned m_x;
        unsigned m_y;
    };

    Console::Console()
        : Object("/System/Devices/Console", InternalFlags::Persistent),
          m_backgroundColor(static_cast<uint16_t>(Color::Black) << 4), m_foregroundColor(Color::White),
          m_frameBuffer(reinterpret_cast<uint16_t *>(0xffffffff800b8000)), m_x(0), m_y(0)
    {
        ClearScreen();
        InitializationComplete();
    }

    void Console::ClearScreen()
    {
        SetBackgroundColor(Color::Black);
        SetForegroundColor(Color::White);

        auto filler = static_cast<uint16_t>(' ') | m_backgroundColor;
        for (int i = 0; i < 2000; ++i)
        {
            m_frameBuffer[i] = filler;
        }

        SetCursorPosition(0, 0);
    }

    size_t Console::GetAttribute(const std::string &name, void *buffer, size_t length)
    {
        auto attr = ParseAttributeName(name);
        if (attr.first != AttributeNamespace::Device)
        {
            return Object::GetAttribute(name, buffer, length);
        }

        if (attr.second == "BackgroundColor")
        {
            if (length >= sizeof(Color))
            {
                *reinterpret_cast<uint16_t *>(buffer) = m_backgroundColor >> 4;
            }

            return sizeof(Color);
        }
        else if (attr.second == "CursorPosition")
        {
            if (length >= sizeof(CursorPosition))
            {
                auto position = reinterpret_cast<CursorPosition *>(buffer);
                position->X = m_x;
                position->Y = m_y;
            }

            return sizeof(CursorPosition);
        }
        else if (attr.second == "ForegroundColor")
        {
            if (length >= sizeof(Color))
            {
                *reinterpret_cast<Color *>(buffer) = m_foregroundColor;
            }

            return sizeof(Color);
        }

        throw NotFoundException();
    }

    std::vector<std::string> Console::GetAttributeList()
    {
        std::vector<std::string> list;
        list.push_back("Device.BackgroundColor");
        list.push_back("Device.CursorPosition");
        list.push_back("Device.ForegroundColor");
        return Object::GetAttributeList(list);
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
            return 0;
        }

        length = std::min(2000 - start, length);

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
        auto attr = ParseAttributeName(name);
        if (attr.first != AttributeNamespace::Device)
        {
            Object::SetAttribute(name, buffer, length, flags);
        }

        if (attr.second == "BackgroundColor")
        {
            if (IsSet(flags, AttributeFlags::CreateOnly))
            {
                throw InvalidParameterException();
            }

            if (length != sizeof(Color))
            {
                throw InvalidParameterException();
            }

            SetBackgroundColor(*reinterpret_cast<const Color *>(buffer));
        }
        else if (attr.second == "ClearScreen")
        {
            if (IsSet(flags, AttributeFlags::ReplaceOnly))
            {
                throw InvalidParameterException();
            }

            ClearScreen();
        }
        else if (attr.second == "CursorPosition")
        {
            if (IsSet(flags, AttributeFlags::CreateOnly))
            {
                throw InvalidParameterException();
            }

            if (length != sizeof(CursorPosition))
            {
                throw InvalidParameterException();
            }

            auto position = reinterpret_cast<const CursorPosition *>(buffer);
            SetCursorPosition(position->X, position->Y);
        }
        else if (attr.second == "ForegroundColor")
        {
            if (IsSet(flags, AttributeFlags::CreateOnly))
            {
                throw AlreadyExistsException();
            }

            if (length != sizeof(Color))
            {
                throw InvalidParameterException();
            }

            SetForegroundColor(*reinterpret_cast<const Color *>(buffer));
        }
        else
        {
            throw NotFoundException();
        }
    }

    void Console::SetBackgroundColor(Color color)
    {
        m_backgroundColor = static_cast<unsigned>(color) << 4;
    }

    void Console::SetForegroundColor(Color color)
    {
        m_foregroundColor = color;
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

        switch (chr)
        {
        case '\n':
            m_x = 0;
            ++m_y;
            break;

        case '\r':
            m_x = 0;
            break;

        case 8:
            if (m_x == 0)
            {
                if (m_y > 0)
                {
                    --m_y;
                    m_x = 79;
                    *(pChar - 1) = static_cast<uint16_t>(m_backgroundColor) |
                                   static_cast<uint16_t>(m_foregroundColor) |
                                   ' ';
                }
            }
            else
            {
                --m_x;
                *(pChar - 1) = static_cast<uint16_t>(m_backgroundColor) |
                               static_cast<uint16_t>(m_foregroundColor) |
                               ' ';
            }
            break;

        default:
            ++m_x;
            *pChar = static_cast<uint16_t>(m_backgroundColor) |
                     static_cast<uint16_t>(m_foregroundColor) |
                     chr;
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
                m_frameBuffer[i] = m_frameBuffer[i + 80];
            }
            for (int i = 1920; i < 2000; ++i)
            {
                m_frameBuffer[i] = ' ';
            }
        }

        SetCursorPosition(m_x, m_y);
    }
}
