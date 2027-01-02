/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the built-in keyboard and touchpad
 *   Desktop Tools
 **********************************************************/
#include "input.h"

#include "display.h"
#include "hdmi.h"
#include "monitor.h"
#include "power.h"
#include "smc.h"
#include "sound.h"
#include "speakers.h"
#include "usb.h"

namespace desktop::macmodel {
namespace {
// One processor at a time, whichever of these devices it is using. Taken before the interrupt
// controller's.
Lock InputLock;

/**********************************************************
 *   The keyboard and touchpad
 *
 *   One device, which sends and takes packets of a fixed size, and holds its interrupt low while it
 *   has one to send. The layouts are those drivers/applespihid/protocol.cpp gives.
 **********************************************************/

constexpr uint32_t kPacketSize = 256;
constexpr uint32_t kPacketHeader = 8;
constexpr uint32_t kPacketData = kPacketSize - kPacketHeader - 2;
constexpr uint32_t kMessageHeader = 8;
constexpr uint32_t kLongestBody = 512;
constexpr uint32_t kQueueLength = 64;

constexpr uint8_t kReport = 0x20;
constexpr uint8_t kRequest = 0x40;
constexpr uint8_t kKeyboard = 1;
constexpr uint8_t kTouchpad = 2;

// What answers for the device as a whole, with an identifier of zero whatever the request's.
constexpr uint8_t kInformationDevice = 0xd0;

// How long after it is enabled the device can be spoken to.
constexpr uint64_t kStartTime = 40 * 1000 * 1000;

uint8_t Queue[kQueueLength][kPacketSize];
uint32_t QueueFirst;
uint32_t QueueCount;
bool Enabled;
uint64_t EnabledAt;
bool SendsContacts;

// What a read takes when nothing is queued: flags of its own, then the product and version.
constexpr uint8_t kIdle[] = {0x80, 0x11, 0x00, 0x01, 0x43, 0x03, 0x52, 0x03};
constexpr uint8_t kIdleChecksum[] = {0x85, 0x04};

uint8_t idleByte(uint32_t at) {
  if (at < sizeof(kIdle)) {
    return kIdle[at];
  }
  auto end = kPacketSize - sizeof(kIdleChecksum);
  return (at < end) ? 0 : kIdleChecksum[at - end];
}

// The transfer under way: how far it is, and what arrived if it is a request.
uint8_t Arrived[kPacketSize];
uint32_t Position;
bool Asking;

// Modifiers, a byte kept for the manufacturer, six keys, eject and Apple's fn key, and the lights.
constexpr uint8_t kKeyboardDescriptor[] = {
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15,
    0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75,
    0x03, 0x91, 0x01, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x26, 0xff, 0x00, 0x05, 0x07, 0x19,
    0x00, 0x29, 0xff, 0x81, 0x00, 0x05, 0x0c, 0x75, 0x01, 0x95, 0x01, 0x09, 0xb8, 0x15, 0x00,
    0x25, 0x01, 0x81, 0x02, 0x05, 0xff, 0x09, 0x03, 0x75, 0x07, 0x95, 0x01, 0x81, 0x02, 0xc0,
};

// Two numbers whose meaning is not known, how many devices there are, and the identifiers they
// would have on USB.
constexpr uint8_t kInformation[] = {0, 0, 0, 0, 2, 0, 0xac, 0x05, 0x43, 0x03, 0x52, 0x03};

// 160 by 100 mm, with positions around the middle.
constexpr uint8_t kDimensions[] = {
    0x02, 0x80, 0x3e, 0x00, 0x00, 0x10, 0x27, 0x00, 0x00,
    0xc0, 0xe0, 0x78, 0xec, 0x40, 0x1f, 0x88, 0x13,
};

uint16_t checksum(const uint8_t *bytes, uint32_t length) {
  uint16_t value = 0;
  for (uint32_t i = 0; i < length; ++i) {
    value ^= bytes[i];
    for (int bit = 0; bit < 8; ++bit) {
      value = static_cast<uint16_t>((value >> 1) ^ ((value & 1) ? 0xa001 : 0));
    }
  }
  return value;
}

void put16(uint8_t *bytes, uint32_t value) {
  bytes[0] = static_cast<uint8_t>(value);
  bytes[1] = static_cast<uint8_t>(value >> 8);
}

uint32_t get16(const uint8_t *bytes) { return bytes[0] | (uint32_t{bytes[1]} << 8); }

// Queues a message, in as many packets as it takes. One there is no room for is lost.
void sendMessage(uint8_t flags, uint8_t channel, uint8_t device, uint32_t type, uint8_t identifier,
                 const uint8_t *body, uint32_t length) {
  static uint8_t message[kMessageHeader + kLongestBody + 2];
  auto whole = kMessageHeader + length + 2;
  auto packets = (whole + kPacketData - 1) / kPacketData;
  if (QueueCount + packets > kQueueLength) {
    return;
  }

  put16(message, type);
  message[2] = device;
  message[3] = identifier;
  put16(message + 4, 0);
  put16(message + 6, length);
  for (uint32_t i = 0; i < length; ++i) {
    message[kMessageHeader + i] = body[i];
  }
  put16(message + whole - 2, checksum(message, whole - 2));

  for (uint32_t offset = 0; offset < whole; offset += kPacketData) {
    auto part = (whole - offset < kPacketData) ? whole - offset : kPacketData;
    auto *packet = Queue[(QueueFirst + QueueCount++) % kQueueLength];
    packet[0] = flags;
    packet[1] = channel;
    put16(packet + 2, offset);
    put16(packet + 4, whole - offset - part);
    put16(packet + 6, part);
    for (uint32_t i = 0; i < kPacketData; ++i) {
      packet[kPacketHeader + i] = (i < part) ? message[offset + i] : 0;
    }
    put16(packet + kPacketSize - 2, checksum(packet, kPacketSize - 2));
  }
}

void answer(const uint8_t *packet) {
  auto length = get16(packet + 6);
  const auto *message = packet + kPacketHeader;
  if ((packet[0] != kRequest) || (length < kMessageHeader + 2) || (length > kPacketData) ||
      (checksum(packet, kPacketSize - 2) != get16(packet + kPacketSize - 2)) ||
      (checksum(message, length - 2) != get16(message + length - 2)) ||
      (get16(message + 6) != length - kMessageHeader - 2)) {
    fail("a damaged request to the keyboard, of type", get16(message));
  }

  auto type = get16(message);
  auto device = message[2];
  const auto *body = message + kMessageHeader;
  auto bodyLength = get16(message + 6);
  switch (type) {
  case 0x0120:
    body = kInformation;
    bodyLength = sizeof(kInformation);
    break;
  case 0x1020:
    body = kKeyboardDescriptor;
    bodyLength = (device == kKeyboard) ? sizeof(kKeyboardDescriptor) : 0;
    break;
  case 0xd932:
    body = kDimensions;
    bodyLength = sizeof(kDimensions);
    break;
  case 0x0252:
    SendsContacts = (bodyLength == 2) && (body[0] == kTouchpad) && (body[1] == 1);
    break;
  case 0x0151:
    break;
  default:
    fail("a request the keyboard does not know,", type);
  }
  auto identifier = (packet[1] == kInformationDevice) ? uint8_t{0} : message[3];
  sendMessage(kRequest, packet[1], device, type, identifier, body, bodyLength);
}

void enableDevice(bool on) {
  if (on && !Enabled) {
    EnabledAt = nanoseconds();
    QueueCount = 0;
    SendsContacts = false;
  }
  Enabled = on;
}

bool deviceInterrupts() { return Enabled && QueueCount; }

// A byte each way. What the processor sends first says whether it is asking or taking a packet.
uint8_t exchange(uint8_t sent) {
  constexpr uint8_t kStatus[] = {0xac, 0x27, 0x68, 0xd5};
  auto at = Position++;
  if (!Enabled || (nanoseconds() - EnabledAt < kStartTime)) {
    return 0;
  }
  if (!at) {
    Asking = sent != 0;
  }
  if (at < kPacketSize) {
    Arrived[at] = sent;
    return Asking ? 0 : QueueCount ? Queue[QueueFirst][at] : idleByte(at);
  }
  return (Asking && (at < kPacketSize + sizeof(kStatus))) ? kStatus[at - kPacketSize] : 0;
}

void selectDevice(bool on) {
  if (on) {
    Position = 0;
    Asking = false;
  } else if (Enabled && (Position >= kPacketSize)) {
    if (Asking) {
      answer(Arrived);
    } else if (QueueCount) {
      QueueFirst = (QueueFirst + 1) % kQueueLength;
      --QueueCount;
    }
  }
}

/**********************************************************
 *   Pin controllers
 **********************************************************/

constexpr uint32_t kPinLevel = 1u << 0;
constexpr uint32_t kPinInput = 1u << 9;
constexpr uint32_t kGroups = 7;
constexpr uint32_t kStatusWords = 8;
constexpr uint64_t kPinStatus = 0x800;
constexpr uint64_t kGroupStride = 0x40;

uint32_t modeOf(uint32_t configuration) { return (configuration >> 1) & 7; }
uint32_t chosenFunction(uint32_t configuration) { return (configuration >> 5) & 3; }
constexpr uint32_t kModeOutput = 1;
constexpr uint32_t kModeLevelHigh = 2;
constexpr uint32_t kModeLevelLow = 3;
constexpr uint32_t kModeRises = 4;
constexpr uint32_t kModeFalls = 5;
constexpr uint32_t kModeChanges = 6;

struct Pins {
  uint64_t base;
  uint32_t count;
  uint32_t line;
  DomainName domain;
  uint32_t configuration[256];
  uint32_t pending[kGroups][kStatusWords];

  // The level each pin had when it was last looked at.
  bool was[256];

  // When each pin that is driven high was first, and zero for any other.
  uint64_t highSince[256];
};
Pins Main = {0x39b028000, 255, 0x1ab, kGpio, {}, {}, {}, {}};
Pins Nub = {0x2921f0000, 16, 0x26f, kNubGpio, {}, {}, {}, {}};

constexpr uint32_t kEnablePin = 194;
constexpr uint32_t kInterruptPin = 6;
constexpr uint32_t kFirstSpiPin = 52;
constexpr uint32_t kLastSpiPin = 55;

bool levelOf(const Pins &pins, uint32_t pin) {
  if ((&pins == &Nub) && (pin == kInterruptPin)) {
    return !deviceInterrupts();
  }
  if ((&pins == &Nub) && (pin == kPlugPin)) {
    return somethingPlugged();
  }
  if ((&pins == &Main) && (pin == kPortPin)) {
    return !portInterrupts();
  }
  if ((&pins == &Main) && (pin == kJackPin)) {
    return !jackInterrupts();
  }
  auto configuration = pins.configuration[pin];
  return (modeOf(configuration) == kModeOutput) && (configuration & kPinLevel);
}

// Notes every pin whose level, or the change of it, is what it interrupts for, and sets the
// controller's lines.
void updatePins(Pins &pins) {
  for (uint32_t pin = 0; pin < pins.count; ++pin) {
    auto configuration = pins.configuration[pin];
    auto mode = modeOf(configuration);
    auto level = levelOf(pins, pin);
    auto changed = level != pins.was[pin];
    pins.was[pin] = level;
    if ((configuration & kPinInput) &&
        ((mode == (level ? kModeLevelHigh : kModeLevelLow)) ||
         (changed && ((mode == kModeChanges) || (mode == (level ? kModeRises : kModeFalls)))))) {
      auto group = (configuration >> 16) & 7;
      if (group < kGroups) {
        pins.pending[group][pin / 32] |= 1u << (pin % 32);
      }
    }
  }
  for (uint32_t group = 0; group < kGroups; ++group) {
    uint32_t any = 0;
    for (auto word : pins.pending[group]) {
      any |= word;
    }
    setLine(pins.line + group, any != 0);
  }
}

uint32_t *pendingAt(Pins &pins, uint64_t offset) {
  auto group = (offset - kPinStatus) / kGroupStride;
  auto word = (offset - kPinStatus) % kGroupStride / 4;
  if ((offset < kPinStatus) || (group >= kGroups) || (word >= kStatusWords)) {
    fail("a pin controller register that is not there, at", pins.base + offset);
  }
  return &pins.pending[group][word];
}

uint32_t readPins(Pins &pins, uint64_t offset) {
  needPower(pins.domain, pins.base + offset);
  auto pin = static_cast<uint32_t>(offset / 4);
  if (pin < pins.count) {
    return (pins.configuration[pin] & ~kPinLevel) | (levelOf(pins, pin) ? kPinLevel : 0);
  }
  return *pendingAt(pins, offset);
}

void writePins(Pins &pins, uint64_t offset, uint32_t value) {
  needPower(pins.domain, pins.base + offset);
  auto pin = static_cast<uint32_t>(offset / 4);
  if (pin < pins.count) {
    pins.configuration[pin] = value;
    if (!levelOf(pins, pin)) {
      pins.highSince[pin] = 0;
    } else if (!pins.highSince[pin]) {
      pins.highSince[pin] = nanoseconds();
    }
    if ((&pins == &Main) && (pin == kEnablePin)) {
      enableDevice(levelOf(pins, pin));
      updatePins(Nub);
    }
  } else {
    *pendingAt(pins, offset) &= ~value;
  }
  updatePins(pins);
}

/**********************************************************
 *   The SPI controller
 *
 *   A byte takes no time here, so its FIFO of what is to be sent is always empty.
 **********************************************************/

constexpr uint64_t kSpi = 0x39b10c000;
constexpr uint32_t kSpiClock = 24000000;
constexpr uint32_t kDeviceClock = 8000000;
constexpr uint64_t kSetup = 65 * 1000;
constexpr uint64_t kHold = 65 * 1000;
constexpr uint64_t kInactive = 250 * 1000;
constexpr uint32_t kFifoSize = 16;

// As a controller nothing has used: the chip select is its own rather than software's.
struct Spi {
  uint32_t control = 0;
  uint32_t configuration = 0;
  uint32_t pins = 2;
  uint32_t divider = 0;
  uint32_t toReceive = 0;
  uint32_t toSend = 0;
  uint32_t shift = 1u << 24;
  uint32_t pinControl = 1u << 9;
  uint8_t received[kFifoSize] = {};
  uint32_t first = 0;
  uint32_t count = 0;
  uint64_t selectedAt = 0;
  uint64_t deselectedAt = 0;
  uint64_t lastByte = 0;
};
constinit Spi Controller;

bool selected(const Spi &spi) {
  constexpr uint32_t kOverride = 1u << 24;
  constexpr uint32_t kKeepSelect = 1u << 1;
  return !(spi.pins & 2) && !(spi.shift & kOverride) && (spi.pinControl & kKeepSelect);
}

void sendByte(Spi &spi, uint8_t value) {
  auto now = nanoseconds();
  if (!(spi.control & 1) || !selected(spi) || !spi.toSend || !spi.toReceive ||
      (spi.count == kFifoSize)) {
    fail("SPI data sent with nowhere to go, with left to send", spi.toSend);
  }
  if (!(spi.divider / 2) || (kSpiClock / (spi.divider / 2) > kDeviceClock)) {
    fail("SPI data sent faster than the keyboard takes it, with a divider of", spi.divider);
  }
  if (now - spi.selectedAt < kSetup) {
    fail("SPI data sent too soon after the keyboard was selected, in ns", now - spi.selectedAt);
  }
  for (auto pin = kFirstSpiPin; pin <= kLastSpiPin; ++pin) {
    if (chosenFunction(Main.configuration[pin]) != 1) {
      fail("SPI data sent without the controller's pin", pin);
    }
  }
  spi.received[(spi.first + spi.count++) % kFifoSize] = exchange(value);
  --spi.toSend;
  --spi.toReceive;
  spi.lastByte = now;
}

uint32_t readSpi(Spi &spi, uint64_t offset) {
  switch (offset) {
  case 0x00:
    return spi.control;
  case 0x04:
    return spi.configuration;
  case 0x08:
    return 0;
  case 0x0c:
    return spi.pins;
  case 0x20: {
    if (!spi.count) {
      fail("SPI data read before any arrived, with left to receive", spi.toReceive);
    }
    auto value = spi.received[spi.first];
    spi.first = (spi.first + 1) % kFifoSize;
    --spi.count;
    return value;
  }
  case 0x10c:
    return spi.count << 24;
  case 0x150:
    return spi.shift;
  case 0x154:
    return spi.pinControl;
  default:
    fail("a read of an SPI register that is not modeled,", offset);
  }
}

void writeSpi(Spi &spi, uint64_t offset, uint32_t value) {
  auto was = selected(spi);
  switch (offset) {
  case 0x00: {
    constexpr uint32_t kEmptyReceived = 1u << 3;
    spi.control = value & 1;
    if (value & kEmptyReceived) {
      spi.count = 0;
    }
    break;
  }
  case 0x04:
    spi.configuration = value;
    break;
  case 0x08:
  case 0x38:
    break;
  case 0x0c:
    spi.pins = value;
    break;
  case 0x10:
    sendByte(spi, static_cast<uint8_t>(value));
    break;
  case 0x30:
    spi.divider = value;
    break;
  case 0x34:
    spi.toReceive = value;
    break;
  case 0x4c:
    spi.toSend = value;
    break;
  case 0x150:
    spi.shift = value;
    break;
  case 0x154:
    spi.pinControl = value;
    break;
  default:
    fail("a write to an SPI register that is not modeled,", offset);
  }

  if (auto is = selected(spi); is != was) {
    auto now = nanoseconds();
    if (is && spi.deselectedAt && (now - spi.deselectedAt < kInactive)) {
      fail("the keyboard selected again too soon, in ns", now - spi.deselectedAt);
    }
    if (!is && spi.lastByte && (now - spi.lastByte < kHold)) {
      fail("the keyboard deselected too soon after the last byte, in ns", now - spi.lastByte);
    }
    (is ? spi.selectedAt : spi.deselectedAt) = now;
    selectDevice(is);
    updatePins(Nub);
  }
}

bool within(uint64_t address, uint64_t base) {
  return (address >= base) && (address < base + 0x4000);
}

// What the SMC is told from outside: the four letters of a key and its value, or what it is to say
// happened.
constexpr uint8_t kKeyChange = 3;
constexpr uint8_t kNotice = 4;

// What the chip that runs the USB-C port says from now on: its status, and what the port carries.
constexpr uint8_t kPlugChange = 5;

// That what is on the screen is to be drawn where it can be read.
constexpr uint8_t kDraw = 6;

// Whether a monitor is in the HDMI port.
constexpr uint8_t kMonitorChange = 7;

// That what the speakers' amplifiers measure is silence from now on.
constexpr uint8_t kBreakSpeakers = 8;

// A report under way, as text: which device it is from, then its bytes, all in hexadecimal.
uint8_t Text[1 + kLongestBody];
uint32_t TextDigits;
bool TextStarted;

void deliver() {
  auto length = TextDigits / 2;
  auto device = Text[0];
  if ((TextDigits % 2) || (length < 2)) {
    return;
  }
  auto word = [](const uint8_t *bytes) {
    return (uint32_t{bytes[0]} << 24) | (uint32_t{bytes[1]} << 16) | (uint32_t{bytes[2]} << 8) |
           bytes[3];
  };
  if ((device == kKeyChange) && (length == 9)) {
    changeKey(word(Text + 1), word(Text + 5));
  } else if ((device == kNotice) && (length == 5)) {
    notice(word(Text + 1));
  } else if ((device == kPlugChange) && (length == 9)) {
    changePlug(word(Text + 1), word(Text + 5));
  } else if (device == kDraw) {
    drawDisplay();
  } else if (device == kMonitorChange) {
    changeMonitor(Text[1]);
  } else if (device == kBreakSpeakers) {
    breakSpeakers();
  } else if (!Enabled) {
    return;
  } else if (device == kKeyboard) {
    sendMessage(kReport, device, device, 0x0110, 0, Text + 1, length - 1);
  } else if ((device == kTouchpad) && SendsContacts) {
    sendMessage(kReport, device, device, 0x0210, 0, Text + 1, length - 1);
  }
}
} // namespace

uint64_t drivesHighSince(uint32_t pin) {
  Region region(InputLock);
  return Main.highSince[pin];
}

uint64_t resetReleasedSince(uint32_t pin) {
  Region region(InputLock);
  return Nub.highSince[pin];
}

void pinChanged() {
  Region region(InputLock);
  updatePins(Main);
}

uint32_t functionOf(uint32_t pin) {
  Region region(InputLock);
  return chosenFunction(Main.configuration[pin]);
}

bool isInput(uint64_t address) {
  return within(address, Main.base) || within(address, Nub.base) || within(address, kSpi);
}

uint32_t readInput(uint64_t address) {
  Region region(InputLock);
  if (within(address, kSpi)) {
    needPower(kSpi3, address);
    return readSpi(Controller, address - kSpi);
  }
  auto &pins = within(address, Main.base) ? Main : Nub;
  return readPins(pins, address - pins.base);
}

void writeInput(uint64_t address, uint32_t value) {
  Region region(InputLock);
  if (within(address, kSpi)) {
    needPower(kSpi3, address);
    writeSpi(Controller, address - kSpi, value);
    return;
  }
  auto &pins = within(address, Main.base) ? Main : Nub;
  writePins(pins, address - pins.base, value);
}

void takeCharacter(char character) {
  Region region(InputLock);
  if (character == '~') {
    TextStarted = true;
    TextDigits = 0;
    return;
  }
  if (!TextStarted) {
    return;
  }

  uint32_t digit = 16;
  if ((character >= '0') && (character <= '9')) {
    digit = static_cast<uint32_t>(character - '0');
  } else if ((character >= 'a') && (character <= 'f')) {
    digit = static_cast<uint32_t>(character - 'a') + 10;
  }
  if ((digit == 16) || (TextDigits == 2 * sizeof(Text))) {
    TextStarted = false;
    if (digit == 16) {
      deliver();
      updatePins(Nub);
      updatePins(Main);
    }
    return;
  }
  auto &byte = Text[TextDigits++ / 2];
  byte = static_cast<uint8_t>((byte << 4) | digit);
}
} // namespace desktop::macmodel
