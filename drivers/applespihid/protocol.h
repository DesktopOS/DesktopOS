/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple's HID over SPI
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// How the keyboard and touchpad of Apple's laptops are spoken to over SPI: messages, each with a
// checksum, carried in packets of a fixed size that have their own. Kept apart from the driver so
// it can be tested on the build machine. The layouts are OpenBSD's (aplhidev.c, ISC).
namespace desktop::apple_spi_hid {
constexpr size_t kPacketSize = 256;
using Packet = std::array<uint8_t, kPacketSize>;

// What a packet or a message is for.
enum class Device : uint8_t { kKeyboard = 1, kTouchpad = 2, kInformation = 208 };

constexpr uint16_t kGetInformation = 0x0120;
constexpr uint16_t kGetDescriptor = 0x1020;
constexpr uint16_t kKeyboardReport = 0x0110;
constexpr uint16_t kTouchpadReport = 0x0210;
constexpr uint16_t kSetLights = 0x0151;
constexpr uint16_t kSetTouchpadMode = 0x0252;
constexpr uint16_t kGetDimensions = 0xd932;

// The touchpad mode that reports every contact, rather than acting as a mouse.
constexpr uint8_t kTouchpadContacts = 1;

struct Message {
  // Whether the device sent it in answer to a request, rather than by itself.
  bool answer = false;

  // The packet's device, and the one the message names, which differ for a request about another.
  uint8_t channel = 0;
  uint8_t device = 0;
  uint16_t type = 0;

  // The request's in an answer from the touchpad, and zero in one from kInformation.
  uint8_t identifier = 0;
  std::vector<uint8_t> body;
};

// CRC-16 with the polynomial 0x8005, reflected, from zero.
uint16_t checksum(std::span<const uint8_t> bytes);

// The packet that sends a request, whose body is a few bytes at most.
Packet request(Device channel, uint8_t device, uint16_t type, uint8_t identifier,
               std::span<const uint8_t> body, uint16_t answerLength);

// Puts messages longer than a packet back together.
class Assembler {
public:
  enum class Result {
    // The device had nothing to send.
    kEmpty,
    // Damaged, or not where the message under way goes on. What was gathered of it is dropped.
    kInvalid,
    kPartial,
    kMessage,
  };

  // Takes the next packet. With kMessage, `message` is the one it completed.
  Result add(const Packet &packet, Message &message);

private:
  std::vector<uint8_t> gathered_;
  size_t expected_ = 0;
  uint8_t flags_ = 0;
  uint8_t channel_ = 0;
};

// The touchpad's surface, as it answers kGetDimensions: its size, and the range of positions on it.
struct Dimensions {
  uint32_t widthMicrometers = 0;
  uint32_t heightMicrometers = 0;
  int32_t left = 0;
  int32_t right = 0;

  // Positions grow away from the user.
  int32_t bottom = 0;
  int32_t top = 0;
};
std::optional<Dimensions> readDimensions(std::span<const uint8_t> body);

struct Touch {
  // From the surface's left and top edges.
  int32_t x = 0;
  int32_t y = 0;
  uint32_t identifier = 0;
};

struct TouchFrame {
  std::vector<Touch> touches;

  // Where contacts that ended were last. Each is in one frame.
  std::vector<Touch> lifted;
  bool button = false;
};

// Reads the touchpad's reports, which say where contacts are and not which is which from one report
// to the next. Each contact is taken for the nearest of the last report's within reach.
class TouchReader {
public:
  explicit TouchReader(const Dimensions &dimensions) : dimensions_(dimensions) {}

  // Nothing if the report is too short to be one.
  std::optional<TouchFrame> read(std::span<const uint8_t> body);

private:
  Dimensions dimensions_;
  std::vector<Touch> last_;
  uint32_t next_ = 0;
};
} // namespace desktop::apple_spi_hid
