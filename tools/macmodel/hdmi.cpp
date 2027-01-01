/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the HDMI port
 *   Desktop Tools
 **********************************************************/
#include "hdmi.h"

#include "display.h"
#include "monitor.h"
#include "phy.h"
#include "power.h"
#include "smc.h"

namespace desktop::macmodel {
namespace {
/**********************************************************
 *   The PHY and the crossbar
 **********************************************************/

constinit Phy PortPhy(0x1300000000);
constexpr uint64_t kCrossbar = 0x130304c000;
constexpr uint64_t kCrossbarSize = 0x4000;
Kept Crossbar;

// The PHY's number, as the coprocessor is told it.
constexpr uint32_t kTarget = (1u << 15) | (3u << 4);

// What of the crossbar is on for the first display and the PHY's second output, where nothing else
// is connected to that.
bool crossed() {
  auto at = [](uint32_t offset) { return Crossbar.at(kCrossbar + offset); };
  constexpr uint32_t kDisplay = 1u << 0;
  constexpr uint32_t kPhy = 1u << 8;
  return (at(0xc00) == 5) && (at(0x000) & kDisplay) && (at(0x008) & kDisplay) &&
         !(at(0x004) & kDisplay) && (at(0x020) & kDisplay) && (at(0x02c) & kDisplay) &&
         !(at(0x028) & kDisplay) && (at(0x040) & kPhy) && (at(0x04c) & kPhy) &&
         !(at(0x048) & kPhy) && (at(0x050) & kDisplay) && (at(0x070) & kPhy) &&
         !(at(0x060) & 0xf00f00);
}

/**********************************************************
 *   Services
 *
 *   Each endpoint has a ring for either side in memory the driver gives it. An entry has a header
 *   for what the ring needs, one for which entry it is and one for what it is about.
 **********************************************************/

constexpr uint64_t kHello = 0x80;
constexpr uint64_t kWantMemory = 0x89;
constexpr uint64_t kDriversRing = 0x8a;
constexpr uint64_t kOwnRing = 0x8b;
constexpr uint64_t kMemory = 0xa1;
constexpr uint64_t kStart = 0xa3;
constexpr uint64_t kWrote = 0xa2;

constexpr uint64_t kTag = 0xcafe;
constexpr uint32_t kRingSize = 0x4000;
constexpr uint32_t kRingHeader = 0xc0;
constexpr uint32_t kEntries = kRingSize - kRingHeader;
constexpr uint32_t kRead = 0x40;
constexpr uint32_t kWritten = 0x80;
constexpr uint32_t kMagic = 0x20504f49;
constexpr uint32_t kCallMagic = 0x69706378;
constexpr uint32_t kLongest = 0x200;

#pragma pack(push, 1)
struct Entry {
  uint32_t magic;
  uint32_t size;
  uint32_t channel;
  uint32_t kind;
  uint8_t version;
  uint16_t sequence;
  uint8_t reserved0[5];
  uint64_t time;
  uint32_t length;
  uint8_t bodyVersion;
  uint8_t category;
  uint16_t subject;
  uint64_t bodyTime;
  uint16_t tag;
  uint16_t reserved1;
  uint32_t inlineLength;
};
static_assert(sizeof(Entry) == 56);
constexpr uint32_t kHeaders = sizeof(Entry) - 16;

struct Command {
  uint32_t failure;
  uint64_t output;
  uint64_t input;
  uint32_t outputSize;
  uint32_t inputSize;
  uint8_t cookies[2];
};

struct CallHeader {
  uint8_t reserved0[2];
  uint16_t group;
  uint32_t command;
  uint32_t size;
  uint32_t magic;
  uint8_t reserved1[48];
};

struct Asked {
  uint32_t failure;
  uint32_t reserved0;
  uint32_t function;
  uint32_t size;
  uint32_t magic;
  uint8_t reserved1[48];
};
#pragma pack(pop)

constexpr uint16_t kAnnounce = 0x30;
constexpr uint16_t kWithdraw = 0x32;
constexpr uint16_t kFunction = 0xc0;

struct Endpoint {
  uint32_t number;
  uint64_t memory = 0;
  bool running = false;
  uint16_t sequence = 0;
};
constinit Endpoint Endpoints[] = {
    {.number = 0x20}, {.number = 0x23}, {.number = 0x28}, {.number = 0x2a}};
Endpoint &Displays = Endpoints[2];
Endpoint &Ports = Endpoints[3];

// Where the service for a display is, and that for the port, of which there are two.
constexpr uint32_t kDisplayChannel = 1;
constexpr uint32_t kPortChannel = 1;
constexpr uint32_t kOtherPortChannel = 3;

uint32_t ringWord(const Endpoint &endpoint, uint32_t ring, uint32_t at) {
  uint32_t value = 0;
  reachFromPort(endpoint.memory + ring * kRingSize + at, &value, sizeof(value), false);
  return value;
}
void setRingWord(const Endpoint &endpoint, uint32_t ring, uint32_t at, uint32_t value) {
  reachFromPort(endpoint.memory + ring * kRingSize + at, &value, sizeof(value), true);
}
constexpr uint32_t kTheirs = 0;
constexpr uint32_t kOwn = 1;

// Where after an entry the next is.
uint32_t following(uint32_t at, uint32_t size) {
  auto after = (at + 16 + size + 63) & ~63u;
  return (after >= kEntries) ? 0 : after;
}

void put(Endpoint &endpoint, uint32_t channel, uint32_t kind, uint8_t category, uint16_t subject,
         uint16_t tag, const void *payload, uint32_t length) {
  Entry entry = {};
  entry.magic = kMagic;
  entry.size = kHeaders + length;
  entry.channel = channel;
  entry.kind = kind;
  entry.version = 2;
  entry.sequence = endpoint.sequence++;
  entry.length = length;
  entry.bodyVersion = 4;
  entry.category = category;
  entry.subject = subject;
  entry.tag = tag;
  auto at = ringWord(endpoint, kOwn, kWritten);
  auto entries = endpoint.memory + kOwn * kRingSize + kRingHeader;
  if (at + sizeof(entry) + length > kEntries) {
    reachFromPort(entries + at, &entry, 16, true);
    at = 0;
  }
  reachFromPort(entries + at, &entry, sizeof(entry), true);
  reachFromPort(entries + at + sizeof(entry), const_cast<void *>(payload), length, true);
  auto after = following(at, entry.size);
  if (after == ringWord(endpoint, kOwn, kRead)) {
    fail("the HDMI port's services left unread, on endpoint", endpoint.number);
  }
  setRingWord(endpoint, kOwn, kWritten, after);
  sayFromPort(endpoint.number, uint64_t{0x85} << 48);
}

// A service by its name alone, or described as the port's are.
template <size_t kSize>
void announce(Endpoint &endpoint, uint32_t channel, const char (&name)[kSize]) {
  uint8_t payload[68] = {};
  copy(payload, name, kSize);
  put(endpoint, channel, 4, 0, kAnnounce, 0, payload, sizeof(payload));
}

void describe(Endpoint &endpoint, uint32_t channel, const char *name, uint32_t nameLength,
              uint32_t unit) {
  uint8_t payload[kLongest] = {};
  uint32_t length = 32;
  auto word = [&](uint32_t value) {
    copy(payload + length, &value, sizeof(value));
    length += sizeof(value);
  };
  auto text = [&](const char *value, uint32_t size) {
    word((9u << 24) | size);
    copy(payload + length, value, size);
    length += (size + 3) & ~3u;
  };
  copy(payload, "dispext0:dcpdptx", 16);
  word(0xd3);
  word((1u << 24) | 3);
  text("EPICName", 8);
  text(name, nameLength);
  text("EPICProviderClass", 17);
  text("AppleDCPDPTXRemotePort", 22);
  text("EPICUnit", 8);
  word((4u << 24) | 64);
  word(unit);
  word(0);
  put(endpoint, channel, 4, 0, kAnnounce, 0, payload, length);
}

/**********************************************************
 *   The monitor
 **********************************************************/

// Whether one is in the port, which is read without the lock, and how far the coprocessor is with
// it: the driver asked for a display, each question it then has of the driver was answered, and it
// has one.
uint32_t Plugged;
bool Requested;
bool Linked;

// What it asks before there is a link: a function, the number it gives and the number it expects.
struct LinkQuestion {
  uint32_t function;
  uint32_t given;
  uint32_t expected;
};
constexpr uint32_t kRate = 0x14;
constexpr uint32_t kLanes = 4;
constexpr LinkQuestion kQuestions[] = {
    {2, 0, 3},         {7, 0, 0x1e},  {10, 0, kLanes},      {13, 0, 0}, {18, 0, 0}, {5, 0, 0},
    {9, kRate, kRate}, {8, 0, kRate}, {12, kLanes, kLanes}, {4, 0, 0},  {6, 0, 0},
};
constexpr uint32_t kQuestionCount = sizeof(kQuestions) / sizeof(kQuestions[0]);

// The one it has asked and not been answered, or as many as there are.
uint32_t Question = kQuestionCount;
constexpr uint32_t kNumbers = 48;
constexpr uint32_t kFirstNumber = 16;

void askNext() {
  const auto &question = kQuestions[Question];
  struct {
    Asked asked;
    uint8_t input[kNumbers];
  } payload = {};
  payload.asked.function = question.function;
  payload.asked.size = kNumbers;
  payload.asked.magic = kCallMagic;
  copy(payload.input + kFirstNumber, &question.given, sizeof(question.given));
  put(Ports, kPortChannel, 0, 0x10, kFunction, static_cast<uint16_t>(0x100 + Question), &payload,
      sizeof(Asked) + kNumbers);
}

// The monitor's EDID: its name, its one preferred mode of 3840 by 2160, and an extension.
constexpr uint32_t kEdidSize = 256;
void makeEdid(uint8_t *edid) {
  constexpr uint8_t kStart[] = {
      0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, // what one begins with
      0x35, 0x52, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, // the manufacturer, product and number
      0x01, 0x25, 0x01, 0x04, 0xa5, 0x00, 0x00, 0x78, // the year, the version, and no size
      0x06, 0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54, // colors, those of sRGB
      0x00, 0x00, 0x00,                                                 // no older modes
      0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, // and none of the standard ones
      0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x08, 0xe8, 0x00,
      0x30, 0xf2, 0x70, 0x5a, 0x80, 0xb0, // 3840 by 2160 at 60 Hz
      0x58, 0x8a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x00,
      0x00, 0xfc, 0x00, 'M',  'o',  'd',  'e', // its name
      'l',  ' ',  'H',  'D',  'M',  'I',  '\n', ' ',  ' '};
  clear(edid, kEdidSize);
  copy(edid, kStart, sizeof(kStart));
  for (uint32_t at = sizeof(kStart); at + 18 <= 126; at += 18) {
    edid[at + 3] = 0x10; // nothing
  }
  edid[126] = 1;
  edid[128] = 0x02;
  edid[129] = 0x03;
  edid[130] = 0x04;
  for (uint32_t block = 0; block < kEdidSize; block += 128) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) {
      sum = static_cast<uint8_t>(sum + edid[block + i]);
    }
    edid[block + 127] = static_cast<uint8_t>(-sum);
  }
}

// What a call of the driver's does, in the output that is given back. Input and output begin after
// their headers.
constexpr uint32_t kEdidAt = 56;
uint8_t Output[kEdidAt + kEdidSize];

void answerPort(const CallHeader &header, const uint8_t *input) {
  constexpr uint32_t kRequest = 6;
  constexpr uint32_t kRelease = 7;
  constexpr uint32_t kConnect = 11;
  uint32_t target = 0;
  copy(&target, input + 4, sizeof(target));
  if (header.group) {
    fail("the HDMI port asked for what it is not to be, in group", header.group);
  }
  switch (header.command) {
  case kConnect:
    if ((header.size != 32) || (target != kTarget)) {
      fail("the HDMI port's coprocessor connected to another PHY,", target);
    }
    copy(Output, input, 32);
    break;
  case kRequest:
    if (Requested) {
      fail("a display asked for twice at the HDMI port,", header.size);
    }
    Requested = true;
    break;
  case kRelease:
    Requested = false;
    break;
  default:
    fail("the HDMI port asked for what it is not to be,", header.command);
  }
}

void answerDisplay(const CallHeader &header, const uint8_t *input) {
  uint32_t room = 0;
  copy(&room, input, sizeof(room));
  if ((header.group != 1) || (header.command != 7) || (room != header.size - kEdidAt + 8) ||
      (header.size < sizeof(Output))) {
    fail("a display asked for what it is not to be,", header.command);
  }
  constexpr uint32_t kSize = 8 + kEdidSize;
  copy(Output + 32, &kSize, sizeof(kSize));
  makeEdid(Output + kEdidAt);
}

// Asks for lanes, once there is something to send to and the driver wants a display.
void look() {
  if (Plugged && Requested && !Linked && (Question == kQuestionCount)) {
    Question = 0;
    askNext();
  }
}

void hearCommand(Endpoint &endpoint, const Entry &entry, const uint8_t *payload) {
  Command command;
  copy(&command, payload, sizeof(command));
  CallHeader header;
  reachFromPort(command.input, &header, sizeof(header), false);
  auto port = &endpoint == &Ports;
  auto known = port ? (entry.channel == kPortChannel)
                    : ((&endpoint == &Displays) && (entry.channel == kDisplayChannel) && Linked);
  if (!known || (entry.length != sizeof(command)) || (header.magic != kCallMagic) ||
      (command.inputSize != sizeof(header) + header.size) ||
      (command.outputSize != command.inputSize)) {
    fail("a call of no service of the HDMI port's, on channel", entry.channel);
  }
  uint8_t input[64] = {};
  reachFromPort(command.input + sizeof(header), input,
                (header.size < sizeof(input)) ? header.size : sizeof(input), false);
  clear(Output, sizeof(Output));
  port ? answerPort(header, input) : answerDisplay(header, input);

  reachFromPort(command.output, &header, sizeof(header), true);
  reachFromPort(command.output + sizeof(header), Output,
                (header.size < sizeof(Output)) ? header.size : sizeof(Output), true);
  command.failure = 0;
  put(endpoint, entry.channel, 4, 0x20, kFunction, entry.tag, &command, sizeof(command));
  look();
}

void hearAnswer(const Entry &entry, const uint8_t *payload) {
  if (!Plugged || (Question == kQuestionCount)) {
    return; // to what it asked before the monitor was taken out
  }
  const auto &question = kQuestions[Question];
  Asked asked;
  uint32_t failure = 0;
  uint32_t given = 0;
  copy(&asked, payload, sizeof(asked));
  copy(&failure, payload + sizeof(asked), sizeof(failure));
  copy(&given, payload + sizeof(asked) + kFirstNumber, sizeof(given));
  if ((entry.tag != 0x100 + Question) || (asked.function != question.function) ||
      (entry.length != sizeof(asked) + kNumbers)) {
    fail("the HDMI port's coprocessor answered what it did not ask, to", question.function);
  }
  constexpr uint32_t kStrength = 4; // whose answer has the number of lanes where others fail
  if ((failure && (question.function != kStrength)) || (given != question.expected)) {
    fail("the HDMI port's coprocessor answered wrongly, to", question.function);
  }
  if ((question.function == 9) && (PortPhy.displayRate() != question.given)) {
    fail("the HDMI port's lanes do not have the rate they were given, but", PortPhy.displayRate());
  }
  if (++Question < kQuestionCount) {
    askNext();
    return;
  }
  Linked = true;
  needLink();
  announce(Displays, kDisplayChannel, "dcpav-service-epic");
  tellOfDisplay(true);
}

void hearEntries(Endpoint &endpoint) {
  for (;;) {
    auto at = ringWord(endpoint, kTheirs, kRead);
    if (at == ringWord(endpoint, kTheirs, kWritten)) {
      return;
    }
    auto entries = endpoint.memory + kTheirs * kRingSize + kRingHeader;
    Entry entry;
    reachFromPort(entries + at, &entry, 16, false);
    if ((entry.magic == kMagic) && (at + 16 + entry.size > kEntries)) {
      at = 0;
    }
    reachFromPort(entries + at, &entry, sizeof(entry), false);
    uint8_t payload[kLongest];
    if ((entry.magic != kMagic) || (entry.size != kHeaders + entry.length) ||
        (entry.length > sizeof(payload))) {
      fail("an entry for the HDMI port's services that is not one, at", at);
    }
    reachFromPort(entries + at + sizeof(entry), payload, entry.length, false);
    setRingWord(endpoint, kTheirs, kRead, following(at, entry.size));
    if ((entry.kind == 3) && (entry.category == 0x30) && (entry.subject == kFunction)) {
      hearCommand(endpoint, entry, payload);
    } else if ((entry.kind == 8) && (entry.category == 0x20) && (entry.subject == kFunction) &&
               (&endpoint == &Ports) && (entry.channel == kPortChannel)) {
      hearAnswer(entry, payload);
    } else {
      fail("an entry the HDMI port's services do not expect, of kind", entry.kind);
    }
  }
}

void begin(Endpoint &endpoint) {
  endpoint.running = true;
  sayFromPort(endpoint.number, uint64_t{0x86} << 48);
  switch (endpoint.number) {
  case 0x20:
    announce(endpoint, 1, "system");
    announce(endpoint, 3, "powerlog-service");
    break;
  case 0x23:
    announce(endpoint, 1, "disp0-service");
    break;
  case 0x2a:
    describe(endpoint, kPortChannel, "dcpdptx-port-epic", 17, 0);
    describe(endpoint, kOtherPortChannel, "dcpdptx-port-epic", 17, 1);
    break;
  }
}
} // namespace

void hearService(uint32_t number, uint64_t message) {
  Endpoint *endpoint = nullptr;
  for (auto &each : Endpoints) {
    if (each.number == number) {
      endpoint = &each;
    }
  }
  if (!endpoint) {
    fail("a service of an endpoint the HDMI port does not have,", number);
  }
  auto kind = message >> 48;
  constexpr uint64_t kUnits = kRingSize / 64;
  if ((kind == kHello) && !endpoint->memory) {
    sayFromPort(number, (uint64_t{0xa0} << 48) | 8);
    sayFromPort(number, (kWantMemory << 48) | (2 * kUnits << 16) | kTag);
  } else if ((kind == kMemory) && !endpoint->memory) {
    endpoint->memory = message & 0xffffffffffff;
    for (auto ring = kTheirs; ring <= kOwn; ++ring) {
      for (uint32_t at = 0; at < kRingHeader; at += 4) {
        if (ringWord(*endpoint, ring, at)) {
          fail("the HDMI port's services given memory that is not cleared, at", endpoint->memory);
        }
      }
      setRingWord(*endpoint, ring, 0, kEntries);
      sayFromPort(number, ((ring ? kOwnRing : kDriversRing) << 48) | (ring * kUnits << 32) |
                              (kUnits << 16) | kTag);
    }
  } else if ((kind == kStart) && endpoint->memory && !endpoint->running) {
    begin(*endpoint);
  } else if ((kind == kWrote) && endpoint->running) {
    hearEntries(*endpoint);
  } else {
    fail("the HDMI port's services told what they do not expect,", message);
  }
}

void needLink() {
  if (!crossed()) {
    fail("the HDMI port's PHY is not connected to its display,", Crossbar.at(kCrossbar + 0x60));
  }
  if (PortPhy.displayRate() != kRate) {
    fail("the HDMI port's lanes do not carry a display,", PortPhy.displayRate());
  }
}

void changePort(bool in) {
  if (__atomic_exchange_n(&Plugged, uint32_t{in}, __ATOMIC_ACQ_REL) == in) {
    return;
  }
  Question = kQuestionCount;
  if (in) {
    look();
  } else if (Linked) {
    Linked = false;
    put(Displays, kDisplayChannel, 0, 0, kWithdraw, 0, nullptr, 0);
    tellOfDisplay(false);
  }
}

bool somethingPlugged() { return __atomic_load_n(&Plugged, __ATOMIC_ACQUIRE) && convertsToHdmi(); }

bool isPort(uint64_t address) {
  return PortPhy.has(address) || ((address >= kCrossbar) && (address < kCrossbar + kCrossbarSize));
}

// The driver is the only one that uses them, so they have no lock.
uint32_t readPortRegister(uint64_t address) {
  needPower(kPort3, address);
  return PortPhy.has(address) ? PortPhy.read(address) : Crossbar.at(address);
}

void writePortRegister(uint64_t address, uint32_t value) {
  needPower(kPort3, address);
  PortPhy.has(address) ? PortPhy.write(address, value) : Crossbar.set(address, value);
}
} // namespace desktop::macmodel
