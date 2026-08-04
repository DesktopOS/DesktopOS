/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console driver
 *   Desktop Core Driver
 **********************************************************/
#include <cstdint>
#include <desktop/debug.h>
#include <desktop/io.h>
#include <desktop/object.h>
#include <desktop/types.h>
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

  uint16_t backgroundColor_;
  Color foregroundColor_;
  uint16_t *frameBuffer_;
  unsigned x_;
  unsigned y_;
};

Console::Console()
    : Object("/System/Devices/Console", InternalFlags::kPersistent),
      backgroundColor_(static_cast<uint16_t>(Color::kBlack) << 4), foregroundColor_(Color::kWhite),
      frameBuffer_(reinterpret_cast<uint16_t *>(0xffffffff800b8000)), x_(0), y_(0) {
  clearScreen();
  initializationComplete();
}

void Console::clearScreen() {
  setBackgroundColor(Color::kBlack);
  setForegroundColor(Color::kWhite);

  auto filler = static_cast<uint16_t>(' ') | backgroundColor_;
  for (int i = 0; i < 2000; ++i) {
    frameBuffer_[i] = filler;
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
      *reinterpret_cast<uint16_t *>(buffer) = backgroundColor_ >> 4;
    }

    return sizeof(Color);
  } else if (attr.second == "CursorPosition") {
    if (length >= sizeof(CursorPosition)) {
      auto position = reinterpret_cast<CursorPosition *>(buffer);
      position->x = x_;
      position->y = y_;
    }

    return sizeof(CursorPosition);
  } else if (attr.second == "ForegroundColor") {
    if (length >= sizeof(Color)) {
      *reinterpret_cast<Color *>(buffer) = foregroundColor_;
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
    buffer[i] = frameBuffer_[i] & 0xFF;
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
    setCursorPosition(position->x, position->y);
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
  backgroundColor_ = static_cast<unsigned>(color) << 4;
}

void Console::setForegroundColor(Color color) { foregroundColor_ = color; }

void Console::setCursorPosition(unsigned x, unsigned y) {
  if ((x > 79) || (y > 24)) {
    throw OutOfBoundsException();
  }

  x_ = x;
  y_ = y;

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

  // Everything the screen shows goes out the serial port as well. This is the one place every
  // console write passes through -- kernel printf, the write system call and any driver holding
  // the console object all end up here -- so mirroring here is what makes a boot something that
  // can be captured and searched rather than read off a text mode screen.
  debugWrite(buffer + start, length);

  return length;
}

void Console::writeChar(char chr) {
  auto pChar = frameBuffer_ + (y_ * 80 + x_);

  switch (chr) {
  case '\n':
    x_ = 0;
    ++y_;
    break;

  case '\r':
    x_ = 0;
    break;

  case 8:
    if (x_ == 0) {
      if (y_ > 0) {
        --y_;
        x_ = 79;
        *(pChar - 1) =
            static_cast<uint16_t>(backgroundColor_) | static_cast<uint16_t>(foregroundColor_) | ' ';
      }
    } else {
      --x_;
      *(pChar - 1) =
          static_cast<uint16_t>(backgroundColor_) | static_cast<uint16_t>(foregroundColor_) | ' ';
    }
    break;

  default:
    ++x_;
    *pChar =
        static_cast<uint16_t>(backgroundColor_) | static_cast<uint16_t>(foregroundColor_) | chr;
  }

  // Wrap to the next line.
  if (x_ > 79) {
    x_ = 0;
    ++y_;
  }

  // Shift the screen up and clear the last line.
  if (y_ > 24) {
    y_ = 24;
    for (int i = 0; i < 1920; ++i) {
      frameBuffer_[i] = frameBuffer_[i + 80];
    }
    for (int i = 1920; i < 2000; ++i) {
      frameBuffer_[i] = ' ';
    }
  }

  setCursorPosition(x_, y_);
}
} // namespace desktop::drivers
