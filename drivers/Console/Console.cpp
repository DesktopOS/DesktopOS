/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console driver
 *   Desktop Core Driver
 **********************************************************/
#include <cstdint>
#include <muon/debug.h>
#include <muon/io.h>
#include <muon/object.h>
#include <muon/types.h>
#include <string>
using namespace desktop::kernel;

namespace desktop::drivers {

class Console : public Object {
public:
  Console();
  size_t getAttribute(const std::string &name, void *buffer, size_t length) override;
  std::vector<std::string> getAttributeList() override;
  uint64_t read(void *buffer, uint64_t length, uint64_t start) override;
  void setAttribute(const std::string &name, const void *buffer, size_t length,
                    AttributeFlags flags) override;

  uint64_t write(const void *buffer, uint64_t length, uint64_t start) override;

private:
  void clearScreen();
  void setBackgroundColor(Color backColor);
  void setCursorPosition(unsigned x, unsigned y);
  void setForegroundColor(Color backColor);
  void writeChar(char chr);

  uint16_t m_backgroundColor;
  Color m_foregroundColor;
  uint16_t *m_frameBuffer;
  unsigned m_x;
  unsigned m_y;
};

Console::Console()
    : Object("/System/Devices/Console", InternalFlags::kPersistent),
      m_backgroundColor(static_cast<uint16_t>(Color::kBlack) << 4),
      m_foregroundColor(Color::kWhite),
      m_frameBuffer(reinterpret_cast<uint16_t *>(0xffffffff800b8000)), m_x(0), m_y(0) {
  clearScreen();
  initializationComplete();
}

void Console::clearScreen() {
  setBackgroundColor(Color::kBlack);
  setForegroundColor(Color::kWhite);

  auto filler = static_cast<uint16_t>(' ') | m_backgroundColor;
  for (int i = 0; i < 2000; ++i) {
    m_frameBuffer[i] = filler;
  }

  setCursorPosition(0, 0);
}

size_t Console::getAttribute(const std::string &name, void *buffer, size_t length) {
  auto attr = parseAttributeName(name);
  if (attr.first != AttributeNamespace::kDevice) {
    return Object::getAttribute(name, buffer, length);
  }

  if (attr.second == "BackgroundColor") {
    if (length >= sizeof(Color)) {
      *reinterpret_cast<uint16_t *>(buffer) = m_backgroundColor >> 4;
    }

    return sizeof(Color);
  } else if (attr.second == "CursorPosition") {
    if (length >= sizeof(CursorPosition)) {
      auto position = reinterpret_cast<CursorPosition *>(buffer);
      position->X = m_x;
      position->Y = m_y;
    }

    return sizeof(CursorPosition);
  } else if (attr.second == "ForegroundColor") {
    if (length >= sizeof(Color)) {
      *reinterpret_cast<Color *>(buffer) = m_foregroundColor;
    }

    return sizeof(Color);
  }

  throw NotFoundException();
}

std::vector<std::string> Console::getAttributeList() {
  std::vector<std::string> list;
  list.push_back("Device.BackgroundColor");
  list.push_back("Device.CursorPosition");
  list.push_back("Device.ForegroundColor");
  return Object::getAttributeList(list);
}

extern "C" Export void initializeDriver(DriverRef driver) { new Console(); }

uint64_t Console::read(void *value, uint64_t length, uint64_t start) {
  auto buffer = reinterpret_cast<char *>(value);
  if (start >= 2000) {
    return 0;
  }

  length = std::min(2000 - start, length);

  for (auto i = start; i < length; ++i) {
    buffer[i] = m_frameBuffer[i] & 0xFF;
  }

  return length;
}

void Console::setAttribute(const std::string &name, const void *buffer, size_t length,
                           AttributeFlags flags) {
  auto attr = parseAttributeName(name);
  if (attr.first != AttributeNamespace::kDevice) {
    Object::setAttribute(name, buffer, length, flags);
  }

  if (attr.second == "BackgroundColor") {
    if (isSet(flags, AttributeFlags::kCreateOnly)) {
      throw InvalidParameterException();
    }

    if (length != sizeof(Color)) {
      throw InvalidParameterException();
    }

    setBackgroundColor(*reinterpret_cast<const Color *>(buffer));
  } else if (attr.second == "ClearScreen") {
    if (isSet(flags, AttributeFlags::kReplaceOnly)) {
      throw InvalidParameterException();
    }

    clearScreen();
  } else if (attr.second == "CursorPosition") {
    if (isSet(flags, AttributeFlags::kCreateOnly)) {
      throw InvalidParameterException();
    }

    if (length != sizeof(CursorPosition)) {
      throw InvalidParameterException();
    }

    auto position = reinterpret_cast<const CursorPosition *>(buffer);
    setCursorPosition(position->X, position->Y);
  } else if (attr.second == "ForegroundColor") {
    if (isSet(flags, AttributeFlags::kCreateOnly)) {
      throw AlreadyExistsException();
    }

    if (length != sizeof(Color)) {
      throw InvalidParameterException();
    }

    setForegroundColor(*reinterpret_cast<const Color *>(buffer));
  } else {
    throw NotFoundException();
  }
}

void Console::setBackgroundColor(Color color) {
  m_backgroundColor = static_cast<unsigned>(color) << 4;
}

void Console::setForegroundColor(Color color) { m_foregroundColor = color; }

void Console::setCursorPosition(unsigned x, unsigned y) {
  if ((x > 79) || (y > 24)) {
    throw OutOfBoundsException();
  }

  m_x = x;
  m_y = y;

  uint16_t position = y * 80 + x;

  writePort8(0x03d4, 0xf);
  writePort8(0x03d5, static_cast<uint8_t>(position));
  writePort8(0x03d4, 0xe);
  writePort8(0x03d5, static_cast<uint8_t>(position >> 8));
}

uint64_t Console::write(const void *value, uint64_t length, uint64_t start) {
  auto buffer = reinterpret_cast<const char *>(value);
  for (uint64_t i = start; i < (start + length); ++i) {
    writeChar(buffer[i]);
  }

  return length;
}

void Console::writeChar(char chr) {
  auto pChar = m_frameBuffer + (m_y * 80 + m_x);

  switch (chr) {
  case '\n':
    m_x = 0;
    ++m_y;
    break;

  case '\r':
    m_x = 0;
    break;

  case 8:
    if (m_x == 0) {
      if (m_y > 0) {
        --m_y;
        m_x = 79;
        *(pChar - 1) = static_cast<uint16_t>(m_backgroundColor) |
                       static_cast<uint16_t>(m_foregroundColor) | ' ';
      }
    } else {
      --m_x;
      *(pChar - 1) =
          static_cast<uint16_t>(m_backgroundColor) | static_cast<uint16_t>(m_foregroundColor) | ' ';
    }
    break;

  default:
    ++m_x;
    *pChar =
        static_cast<uint16_t>(m_backgroundColor) | static_cast<uint16_t>(m_foregroundColor) | chr;
  }

  // Wrap to the next line.
  if (m_x > 79) {
    m_x = 0;
    ++m_y;
  }

  // Shift the screen up and clear the last line.
  if (m_y > 24) {
    m_y = 24;
    for (int i = 0; i < 1920; ++i) {
      m_frameBuffer[i] = m_frameBuffer[i + 80];
    }
    for (int i = 1920; i < 2000; ++i) {
      m_frameBuffer[i] = ' ';
    }
  }

  setCursorPosition(m_x, m_y);
}
} // namespace desktop::drivers
