/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the displays
 *   Desktop Tools
 **********************************************************/
#include "display.h"

#include "../../drivers/appledcp/messages.h"
#include "coprocessor.h"
#include "dart.h"
#include "hdmi.h"
#include "monitor.h"
#include "power.h"

namespace desktop::macmodel {
namespace {
using namespace apple_dcp;

// One processor at a time. Taken before the interrupt controller's, and after the input's.
Lock DisplayLock;

constexpr uint64_t kBlockSize = 0x4000;
constexpr uint32_t kCallsEndpoint = 0x37;

// The coprocessor's own stream, and its DMA's and the display's at the other unit.
constexpr uint32_t kOwnStream = 0;
constexpr uint32_t kTransferStream = 4;
constexpr uint32_t kPictureStream = 0;

// The registers it reaches, and the one of the last of them it is told of.
struct Window {
  uint64_t address;
  uint64_t size;
};
constexpr uint32_t kWindows = 4;
constexpr Window kManager = {0x28e3d0000, 0x4000};

// What a display can show, by the numbers the coprocessor gives its modes.
struct Mode {
  uint32_t identifier;
  uint32_t width;
  uint32_t height;
  uint32_t rate;
  bool preferred;
};
constexpr uint32_t kColor = 1;
constexpr uint32_t kWidth = 3456;
constexpr uint32_t kHeight = 2234;
constexpr Mode kPanelModes[] = {{1, kWidth, kHeight, 60, true}, {2, kWidth, kHeight, 120, false}};
constexpr Mode kMonitorModes[] = {
    {1, 1920, 1080, 60, false}, {2, 1920, 1080, 120, false}, {3, 3840, 2160, 60, true}};

// After the boot loader's picture: what each stream starts with, and a count of the times the
// screen has been drawn.
constexpr uint64_t kTables = 0x1e00000;
constexpr uint64_t kOwnMemory = 0x1e40000;
constexpr uint64_t kOwnPages = 16;
constexpr uint64_t kDrawn = 0x1fffff8;
uint64_t Screen;

/**********************************************************
 *   A coprocessor and its display
 **********************************************************/

constexpr uint64_t kLongest = 0x1100;

struct CallHeader {
  char name[4];
  uint32_t inputSize;
  uint32_t outputSize;
};

// A question of its own: a function's number, how long what it takes and gives is, what it is asked
// with and what the answer has to be.
struct Question {
  uint32_t number;
  uint32_t inputSize;
  uint32_t outputSize;
  void (*ask)(uint8_t *input);
  void (*check)(uint8_t *output);
};

// A question not answered yet, and how much of what it takes the driver has called.
struct Asked {
  const Question *question;
  uint64_t at;
  uint32_t called;
};

// The questions under way, and what to do after the last.
struct Run {
  const Question *questions;
  uint32_t count;
  void (*finished)();
};

// A call of the driver's that has not returned.
struct Call {
  uint32_t name;
  uint64_t output;
};

// What it says on its own account.
struct Notice {
  const Question *question;
  uint32_t value;
};
constexpr uint32_t kMostNotices = 16;

// The picture on the screen, once it is not the boot loader's.
struct Picture {
  uint64_t address;
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  uint32_t top;
  bool tenBits;
};

// One for the built-in display, which is on as the kernel starts, and one for the HDMI port.
struct Unit {
  uint64_t mailbox;
  uint64_t ownUnit;
  uint64_t displayUnit;
  DomainName domain;
  Window windows[kWindows];
  uint64_t scratch;
  const Mode *modes;
  uint32_t modeCount;
  bool builtIn;
  Dart own;
  Dart display;
  Coprocessor processor;

  // Whether the display is on, whether the driver knows that one is there, whether it said how
  // seldom it may show a picture since it last chose a mode, and its mode.
  bool on = false;
  bool announced = false;
  bool paced = false;
  const Mode *mode = nullptr;

  bool started = false;
  uint64_t shared = 0;
  Asked callbacks[2] = {};
  uint32_t depth = 0;
  Run runs[2] = {};
  uint32_t runCount = 0;
  Call command = {};
  Call nested = {};
  Notice notices[kMostNotices] = {};
  uint32_t firstNotice = 0;
  uint32_t noticeCount = 0;
  MemoryAllocated given[2] = {};
  uint32_t swapNumber = 0;
  uint64_t lastTime = 0;
  Picture shown = {};
  bool taken = false;
};

void hear(uint64_t message);
constinit Unit Panel = {
    .mailbox = 0x38bc08000,
    .ownUnit = 0x38b30c000,
    .displayUnit = 0x38b304000,
    .domain = kDisplay,
    .windows = {{0x38a000000, 0x3000000},
                {0x38b320000, 0x4000},
                {0x38b344000, 0x4000},
                {0x38b800000, 0x800000}},
    .scratch = kManager.address + 0x988,
    .modes = kPanelModes,
    .modeCount = sizeof(kPanelModes) / sizeof(kPanelModes[0]),
    .builtIn = true,
    .own = Dart(0x335),
    .display = Dart(0x335),
    .processor = Coprocessor(0x34d, nullptr, hear, kCallsEndpoint),
    .on = true,
    .announced = true,
};
constinit Unit Port = {
    .mailbox = 0x289c08000,
    .ownUnit = 0x28930c000,
    .displayUnit = 0x289304000,
    .domain = kPortDisplay,
    .windows = {{0x288000000, 0x3000000},
                {0x289320000, 0x4000},
                {0x289344000, 0x4000},
                {0x289800000, 0x800000}},
    .scratch = kManager.address + 0x990,
    .modes = kMonitorModes,
    .modeCount = sizeof(kMonitorModes) / sizeof(kMonitorModes[0]),
    .builtIn = false,
    .own = Dart(0x369),
    .display = Dart(0x369),
    .processor = Coprocessor(0x381, nullptr, hear, kCallsEndpoint, kServiceEndpoints, hearService),
};

// The one whose registers are written, or that something happens to.
Unit *It = &Panel;

// What the streams start with, as the boot loader leaves them.
struct Start {
  Unit &unit;
  Dart Unit::*dart;
  uint32_t stream;
  uint64_t slot;
};
Start Starts[] = {
    {Panel, &Unit::own, kOwnStream, 0},         {Panel, &Unit::display, kTransferStream, 1},
    {Panel, &Unit::display, kPictureStream, 2}, {Port, &Unit::own, kOwnStream, 0},
    {Port, &Unit::display, kTransferStream, 1}, {Port, &Unit::display, kPictureStream, 2}};
constexpr size_t kStarts = sizeof(Starts) / sizeof(Starts[0]);

uint64_t rootOf(size_t start) { return Screen + kTables + start * 2 * Dart::kPageSize; }
uint64_t &entryAt(uint64_t table, uint64_t index) {
  return static_cast<uint64_t *>(memoryAt(table, Dart::kPageSize))[index];
}

void checkStarts() {
  for (size_t i = 0; i < kStarts; ++i) {
    if (entryAt(rootOf(i), Starts[i].slot) != Dart::entryFor(rootOf(i) + Dart::kPageSize)) {
      fail("the boot loader's entries in a display's IOMMUs changed, at", rootOf(i));
    }
  }
}

// Copies between memory a stream reaches and the model's.
void reach(Dart &unit, uint32_t stream, uint64_t address, void *own, uint64_t size, bool write) {
  for (auto *at = static_cast<uint8_t *>(own); size;) {
    uint64_t physical = 0;
    if (!unit.translate(stream, address, physical)) {
      fail("a display's coprocessor sent to memory it does not reach, at", address);
    }
    auto part = Dart::kPageSize - address % Dart::kPageSize;
    part = (size < part) ? size : part;
    auto *memory = memoryAt(physical, part);
    write ? copy(memory, at, part) : copy(at, memory, part);
    address += part;
    at += part;
    size -= part;
  }
}

template <typename Value> Value &as(void *bytes) { return *static_cast<Value *>(bytes); }

/**********************************************************
 *   Calls
 *
 *   It asks a good deal of its driver while it starts, one thing at a time, some of it while the
 *   driver has it do something that is part of answering.
 **********************************************************/

constexpr uint64_t kCall = 2;
constexpr uint64_t kReturn = 1u << 6;
constexpr uint32_t kCallback = 0;
constexpr uint32_t kCommand = 2;
constexpr uint32_t kNotice = 3;
constexpr uint64_t kCallbacksAt = 0x60000;
constexpr uint64_t kNoticesAt = 0x40000;
constexpr uint64_t kSharedSize = 0x100000;
constexpr uint32_t named(const char (&name)[5]) {
  return (uint32_t{static_cast<uint8_t>(name[0])} << 24) |
         (uint32_t{static_cast<uint8_t>(name[1])} << 16) |
         (uint32_t{static_cast<uint8_t>(name[2])} << 8) | static_cast<uint8_t>(name[3]);
}

// What the driver has to call before it answers a question.
struct Within {
  uint32_t number;
  uint32_t names[6];
};
constexpr Within kWithin[] = {
    {100, {named("A374")}},
    {206, {named("A131")}},
    {207, {named("A132")}},
    {120,
     {named("A373"), named("A445"), named("A029"), named("A466"), named("A000"), named("A463")}},
};

// Every function the driver calls, with how long what each takes and gives is.
struct Function {
  uint32_t name;
  uint32_t inputSize;
  uint32_t outputSize;
};
constexpr Function kFunctions[] = {
    {named("A000"), 4, 4},
    {named("A029"), 0, 0},
    {named("A131"), 0, 4},
    {named("A132"), 0, 4},
    {named("A373"), 0, 0},
    {named("A374"), 0, 4},
    {named("A401"), 0, 4},
    {named("A407"), sizeof(StartSwap), sizeof(StartedSwap)},
    {named("A408"), sizeof(SubmitSwap), sizeof(SubmittedSwap)},
    {named("A410"), 4, 4},
    {named("A411"), 0, 4},
    {named("A412"), sizeof(SetMode), 4},
    {named("A426"), sizeof(GetColorRemap), kGetColorRemapOutput},
    {named("A441"), sizeof(SetParameter), 4},
    {named("A445"), 0, 4},
    {named("A449"), 4, 4},
    {named("A456"), 0, 0},
    {named("A457"), 4, 4},
    {named("A463"), 0, 4},
    {named("A466"), 4, 0},
    {named("A467"), sizeof(AbortSwaps), kAbortSwapsOutput},
    {named("A472"), sizeof(SetPower), sizeof(PowerSet)},
};

uint8_t Input[kLongest];
uint8_t Output[kLongest];

void send(uint32_t context, uint64_t part, uint64_t offset, const Question &question) {
  CallHeader header = {{static_cast<char>('0' + question.number % 10),
                        static_cast<char>('0' + question.number / 10 % 10),
                        static_cast<char>('0' + question.number / 100), 'D'},
                       question.inputSize,
                       question.outputSize};
  auto at = It->shared + part + offset;
  reach(It->own, kOwnStream, at, &header, sizeof(header), true);
  reach(It->own, kOwnStream, at + sizeof(header), Input, question.inputSize, true);
  auto length = uint64_t{sizeof(header)} + question.inputSize + question.outputSize;
  It->processor.say(kCall | (context << 8) | (offset << 16) | (length << 32));
}

// Puts the next question, or ends what they were for.
void proceed() {
  auto &run = It->runs[It->runCount - 1];
  if (!run.count) {
    --It->runCount;
    run.finished();
    return;
  }
  const auto &question = *run.questions++;
  --run.count;
  clear(Input, sizeof(Input));
  if (question.ask) {
    question.ask(Input);
  }
  It->callbacks[It->depth] = {&question, It->depth * uint64_t{0x2000}, 0};
  send(kCallback, kCallbacksAt, It->callbacks[It->depth++].at, question);
}

void begin(const Question *questions, size_t count, void (*finished)()) {
  It->runs[It->runCount++] = {questions, static_cast<uint32_t>(count), finished};
  proceed();
}

// A display that is plugged in may not say how it is calibrated, which the last of two is about.
const Within *withinOf(uint32_t number) {
  constexpr uint32_t kCalibration = 207;
  for (const auto &each : kWithin) {
    if ((each.number == number) && (It->builtIn || (number != kCalibration))) {
      return &each;
    }
  }
  return nullptr;
}

void hearAnswer() {
  if (!It->depth) {
    fail("the display's coprocessor answered when it asked nothing,", 0);
  }
  auto asked = It->callbacks[--It->depth];
  const auto &question = *asked.question;
  auto within = withinOf(question.number);
  if (within && ((asked.called < 6) && within->names[asked.called])) {
    fail("a question of the display's coprocessor answered without what is part of it,",
         question.number);
  }
  auto at = It->shared + kCallbacksAt + asked.at + sizeof(CallHeader) + question.inputSize;
  clear(Output, sizeof(Output));
  reach(It->own, kOwnStream, at, Output, question.outputSize, false);
  if (question.check) {
    question.check(Output);
  }
  proceed();
}

void notifyNext() {
  const auto &next = It->notices[It->firstNotice];
  clear(Input, sizeof(Input));
  as<uint32_t>(Input + ((next.question->number == 6) ? offsetof(FrameSync, light) : 0)) =
      next.value;
  send(kNotice, kNoticesAt, 0, *next.question);
}

void notify(const Question &question, uint32_t value) {
  if (It->noticeCount == kMostNotices) {
    fail("notices of the display's coprocessor left unanswered,", question.number);
  }
  It->notices[(It->firstNotice + It->noticeCount++) % kMostNotices] = {&question, value};
  if (It->noticeCount == 1) {
    notifyNext();
  }
}

void giveBack(uint32_t context, const Call &call, const void *output, uint64_t size) {
  if (size) {
    reach(It->own, kOwnStream, call.output, const_cast<void *>(output), size, true);
  }
  It->processor.say(kCall | kReturn | (context << 8));
}

/**********************************************************
 *   What it asks as it starts
 **********************************************************/

constexpr char kObject[4] = {'F', 'M', 'O', 'I'};
constexpr char kPower[4] = {'S', 'U', 'M', 'P'};
constexpr uint32_t kLightScale = 65536;

void yes(uint8_t *output) {
  if (output[0] != 1) {
    fail("the display's coprocessor refused something, which was answered with", output[0]);
  }
}

template <size_t kSize> void say(char *into, const char (&text)[kSize]) { copy(into, text, kSize); }

void checkWindow(const Window &window, uint64_t address) {
  for (uint64_t at = 0; at < window.size; at += Dart::kPageSize) {
    uint64_t physical = 0;
    if (!It->own.translate(kOwnStream, address + at, physical) ||
        (physical != window.address + at)) {
      fail("the display's registers are not where its coprocessor was told, at", address + at);
    }
  }
}

template <uint32_t kIndex>
constexpr Question kMapWindow = {
    411, sizeof(MapWindow), sizeof(WindowMapped),
    [](uint8_t *input) {
      auto &asked = as<MapWindow>(input);
      copy(asked.object, "0PSD", 4);
      asked.index = kIndex;
    },
    [](uint8_t *output) {
      const auto &mapped = as<WindowMapped>(output);
      const auto &window = It->windows[kIndex];
      if (mapped.failure || (mapped.physical != window.address) || (mapped.size != window.size)) {
        fail("the display's registers are not the ones its coprocessor asked for, but at",
             mapped.physical);
      }
      checkWindow(window, mapped.address);
    }};

// Memory it is given, which its DMA has to reach too. The second is given back.
constexpr uint64_t kAsked[] = {0x14000, 0x3000};

template <uint32_t kIndex>
constexpr Question kAllocate = {
    451, sizeof(AllocateMemory), sizeof(MemoryAllocated),
    [](uint8_t *input) { as<AllocateMemory>(input).size = kAsked[kIndex]; },
    [](uint8_t *output) {
      auto &given = It->given[kIndex];
      given = as<MemoryAllocated>(output);
      if (!given.memory || (given.size < kAsked[kIndex]) ||
          (kIndex && (given.memory == It->given[0].memory))) {
        fail("the display's coprocessor was not given the memory it asked for, but number",
             given.memory);
      }
      for (uint64_t at = 0; at < given.size; at += 0x1000) {
        auto wrote = given.address + at;
        uint64_t read = 0;
        reach(It->own, kOwnStream, wrote, &wrote, sizeof(wrote), true);
        reach(It->display, kTransferStream, given.address + at, &read, sizeof(read), false);
        if (read != wrote) {
          fail("the display's DMA does not see its coprocessor's memory, at", wrote);
        }
      }
    }};

constexpr Question kStarting[] = {
    {598, 0, 0, nullptr, nullptr},
    {108, 0, 4, nullptr, yes},
    {109, 0, 4, nullptr, yes},
    {110, 0, 4, nullptr, yes},
    {111, 0, 4, nullptr, yes},
    {406, 72, 0, nullptr, nullptr},
    {414, sizeof(NamedNumber), 4,
     [](uint8_t *input) {
       auto &number = as<NamedNumber>(input);
       copy(number.object, kObject, sizeof(kObject));
       say(number.key, "Brightness_Scale");
       number.value = kLightScale;
     },
     yes},
    {413, 4168, 4, nullptr, yes},
    {415, 76, 4, nullptr, yes},
    {112, 0, 4, nullptr,
     [](uint8_t *output) {
       if (output[0] != It->builtIn) {
         fail("a display's coprocessor told wrongly whether it has a light,", output[0]);
       }
     }},
    {113, 0, 4, nullptr, yes},
    {576, 84, 76, [](uint8_t *input) { as<uint32_t>(input) = It->announced; }, nullptr},
    {300, 16, 0, [](uint8_t *input) { as<Published>(input) = {15, 264 * kLightScale}; }, nullptr},
    {100, 0, 0, nullptr, nullptr},
    {401, sizeof(NamedNumber), sizeof(NumberFound),
     [](uint8_t *input) {
       auto &number = as<NamedNumber>(input);
       copy(number.object, kPower, sizeof(kPower));
       say(number.key, "Temperature");
     },
     [](uint8_t *output) {
       const auto &number = as<NumberFound>(output);
       if (!number.found || (number.value < 1000) || (number.value > 5000)) {
         fail("the panel's temperature is not one it may have,", number.value);
       }
     }},
    {206, 0, 4, nullptr, yes},
    {207, 0, 4, nullptr, yes},
    {552, 4164, 4, nullptr, yes},
    {408, 8, 8, nullptr,
     [](uint8_t *output) {
       if (!as<uint64_t>(output)) {
         fail("the display's clock is not known,", 0);
       }
     }},
    {563, 76, 4, nullptr, yes},
    {124, sizeof(ReadNumber), 36, nullptr, nullptr},
    {561, 4164, 4, nullptr, yes},
    {101, 0, 4, nullptr, nullptr},
    {565, 72, 4, nullptr, yes},
    {0, 0, 4, nullptr, yes},
    {1, 0, 4, nullptr, yes},
    {120, 0, 4, nullptr, yes},
    {122, 0, 4, nullptr, nullptr},
};

// What the display can show, as the coprocessor describes things: a value's kind and length, then
// the value, each at a multiple of four bytes.
uint8_t Attributes[kPartSize];
uint32_t AttributesLength;

void put(uint32_t word) {
  copy(Attributes + AttributesLength, &word, sizeof(word));
  AttributesLength += sizeof(word);
}
void put(uint32_t kind, uint32_t length) { put((kind << 24) | length); }
void putNamed(uint32_t count) { put(1, count); }
void putListed(uint32_t count) { put(2, count); }
template <size_t kSize> void putName(const char (&name)[kSize]) {
  put(9, kSize - 1);
  copy(Attributes + AttributesLength, name, kSize - 1);
  AttributesLength += (kSize - 1 + 3) & ~size_t{3};
}
template <size_t kSize> void putNumber(const char (&name)[kSize], uint32_t value) {
  putName(name);
  put(4, 64);
  put(value);
  put(0u);
}
void describeMode(const Mode &mode) {
  putNamed(6);
  putNumber("ID", mode.identifier);
  putNumber("Score", mode.identifier);
  putName("IsPreferred");
  put(11, mode.preferred);
  putName("HorizontalAttributes");
  putNamed(1);
  putNumber("Active", mode.width);
  putName("VerticalAttributes");
  putNamed(2);
  putNumber("Active", mode.height);
  putNumber("PreciseSyncRate", mode.rate << 16);
  putName("ColorModes");
  putListed(1);
  putNamed(6);
  putNumber("ID", kColor);
  putNumber("Score", 1);
  putNumber("EOTF", 0);
  putNumber("PixelEncoding", 0);
  putNumber("Depth", 10);
  putName("IsVirtual");
  put(11, 0);
}
void describeModes() {
  clear(Attributes, sizeof(Attributes));
  AttributesLength = 0;
  put(0xd3u);
  putListed(It->modeCount);
  for (uint32_t i = 0; i < It->modeCount; ++i) {
    describeMode(It->modes[i]);
  }
}

// What the display can show, which a panel's says as it finishes starting and another once it is
// there.
constexpr Question kDescribing[] = {
    {126, 4, 4,
     [](uint8_t *input) {
       describeModes();
       as<uint32_t>(input) = AttributesLength;
     },
     yes},
    {127, sizeof(AttributesPart), 4,
     [](uint8_t *input) {
       auto &part = as<AttributesPart>(input);
       describeModes();
       copy(part.data, Attributes, AttributesLength);
       part.length = AttributesLength;
     },
     yes},
    {128, sizeof(AttributesEnd), 4,
     [](uint8_t *input) { say(as<AttributesEnd>(input).key, "TimingElements"); }, yes},
};

// Asked while it finishes starting, which is part of answering another.
constexpr Question kFinishing[] = {
    {3, 4, sizeof(Bandwidth), nullptr,
     [](uint8_t *output) {
       if (auto scratch = as<Bandwidth>(output).scratch; scratch != It->scratch) {
         fail("the display's coprocessor was told of the wrong register for bandwidth,", scratch);
       }
     }},
    kMapWindow<0>,
    kMapWindow<1>,
    kMapWindow<2>,
    kMapWindow<3>,
    {452, sizeof(MapPhysical), sizeof(PhysicalMapped),
     [](uint8_t *input) { as<MapPhysical>(input) = {kManager.address, kManager.size, {}}; },
     [](uint8_t *output) {
       const auto &mapped = as<PhysicalMapped>(output);
       if (!mapped.memory || (mapped.size != kManager.size)) {
         fail("the register for bandwidth was not mapped, but number", mapped.memory);
       }
       checkWindow(kManager, mapped.address);
     }},
    kAllocate<0>,
    {201, sizeof(MapForDma), sizeof(MappedForDma),
     [](uint8_t *input) { as<MapForDma>(input).memory = It->given[0].memory; },
     [](uint8_t *output) {
       const auto &mapped = as<MappedForDma>(output);
       if (mapped.failure || (mapped.address != It->given[0].address)) {
         fail("the display's DMA was not given the memory it is to use, but", mapped.address);
       }
     }},
    kAllocate<1>,
    {454, 4, 4, [](uint8_t *input) { as<uint32_t>(input) = It->given[1].memory; },
     [](uint8_t *output) {
       yes(output);
       if (It->own.maps(kOwnStream, It->given[1].address) ||
           It->display.maps(kTransferStream, It->given[1].address) ||
           It->display.maps(kPictureStream, It->given[1].address)) {
         fail("memory the display's coprocessor gave back is still in its reach, at",
              It->given[1].address);
       }
     }},
    {209, 0, 8, nullptr, nullptr},
    {582, 8, 4, nullptr, yes},
};

/**********************************************************
 *   The display
 **********************************************************/

constexpr Question kPlugged = {576, 84, 76, nullptr, nullptr};
constexpr Question kShown = {589, 1776, 0, nullptr, nullptr};
constexpr Question kSync = {6, sizeof(FrameSync), 28, nullptr, nullptr};

SubmitSwap Submitted;

void takePicture() {
  const auto &swap = Submitted.swap;
  const auto &surface = Submitted.surfaces[0];
  const auto &source = swap.source[0];
  const auto &place = swap.destination[0];
  Picture picture = {Submitted.addresses[0], source.width, source.height,
                     surface.stride,         place.y,      surface.format == kFormatTenBits};
  if (source.x || source.y || place.x || (place.width != source.width) ||
      (place.height != source.height) || (source.width != It->mode->width) ||
      (place.y > It->mode->height) || (source.height != It->mode->height - place.y)) {
    fail("a picture that does not fit the display, high", source.height);
  }
  if (((surface.format != kFormatBgra) && !picture.tenBits) || (surface.colors != kColorsNative) ||
      (surface.width != picture.width) || (surface.height != picture.height) ||
      (surface.stride < picture.width * 4) || (surface.stride % 64) ||
      (surface.size != surface.stride * surface.height) ||
      (surface.planes[0].stride != surface.stride) || (surface.planeCount != 1)) {
    fail("a picture that is not as it says, with rows of", surface.stride);
  }
  for (uint64_t at = 0; at < surface.size; at += Dart::kPageSize) {
    uint64_t physical = 0;
    if (!It->display.translate(kPictureStream, picture.address + at, physical)) {
      fail("a picture the display does not reach, at", picture.address + at);
    }
  }
  It->shown = picture;
  It->taken = true;
}

void takeSwap() {
  const auto &swap = Submitted.swap;
  constexpr uint32_t kFraction = 28;
  if ((swap.identifier != It->swapNumber) || (swap.enabled != swap.completed)) {
    fail("a picture that was not begun,", swap.identifier);
  }
  if (It->builtIn ? (!swap.time2 || (swap.time2 > swap.time1) || (swap.time3 != swap.time1) ||
                     (swap.time1 <= It->lastTime))
                  : (swap.time1 || swap.time2 || swap.time3)) {
    fail("a picture at a time it cannot be from,", swap.time1);
  }
  It->lastTime = swap.time1;
  if (!It->on || !It->mode) {
    if (It->builtIn) {
      fail("a picture for a display that is off,", swap.identifier);
    }
    return; // as one that is plugged in may be, which then never says that it showed it
  }
  if (swap.enabled & 1) {
    if (Submitted.addresses[0] && !Submitted.surfaceNull[0]) {
      takePicture();
    } else {
      It->shown = {};
      It->taken = true;
    }
  }
  if (swap.lightChanges && !It->builtIn) {
    fail("a light for a display that has none of its own,", swap.light);
  }
  if (swap.lightChanges) {
    // In parts of 65536 of a cd/m².
    auto light = ((1u << kFraction) + (swap.light & ((1u << kFraction) - 1))) >>
                 (kFraction - 16) << ((swap.light >> kFraction) + 1);
    if (swap.lightOn && ((light < (2u << 16)) || (light > (500u << 16)))) {
      fail("a light the panel does not have, in parts of 65536 of a cd/m2,", light);
    }
    notify(kSync, swap.lightOn ? light : 0);
  }
  notify(kShown, swap.identifier);
}

// A panel says what it can show each time it is on. One that is plugged in stays there.
void setPower(bool on) {
  if (on == It->on) {
    return;
  }
  It->on = on;
  It->mode = nullptr;
  It->shown = {};
  if (It->builtIn) {
    It->announced = false;
    notify(kPlugged, on);
  }
}

// Only the panel has variable refresh, down to 24 Hz.
void setPace(const SetParameter &chosen) {
  constexpr uint32_t kSlowest = 24 << 16;
  if ((chosen.parameter != kVariableRefresh) || (chosen.count != kVariableRefreshValues) ||
      (chosen.values[0] && (!It->builtIn || (chosen.values[0] != kSlowest)))) {
    fail("a display's coprocessor told what it is not to be,", chosen.parameter);
  }
  It->paced = true;
}

uint32_t setMode(const SetMode &chosen) {
  if (!It->on || !It->announced) {
    fail("a mode chosen before the display said what it has,", chosen.timing);
  }
  if (!It->paced) {
    fail("a mode chosen without how seldom it may show a picture,", chosen.timing);
  }
  It->paced = false;
  It->mode = nullptr;
  for (uint32_t i = 0; i < It->modeCount; ++i) {
    if (It->modes[i].identifier == chosen.timing) {
      It->mode = &It->modes[i];
    }
  }
  if ((chosen.color != kColor) || !It->mode) {
    fail("a mode the display does not have,", chosen.timing);
  }

  // The link to one that is plugged in is set up again for its mode, as if it had been gone.
  if (!It->builtIn) {
    needLink();
    notify(kPlugged, false);
    notify(kPlugged, true);
  }
  return 0;
}

void hearCommand(uint32_t name, uint32_t outputSize) {
  clear(Output, sizeof(Output));
  if ((name != named("A401")) != It->started) {
    fail("the display's coprocessor started twice, or not before it is used, by", name);
  }
  switch (name) {
  case named("A401"):
    begin(kStarting, sizeof(kStarting) / sizeof(kStarting[0]), [] {
      It->started = true;
      uint32_t started = 1;
      giveBack(kCommand, It->command, &started, sizeof(started));
      It->command = {};
    });
    return;
  case named("A407"):
    as<StartedSwap>(Output).identifier = ++It->swapNumber;
    break;
  case named("A408"):
    takeSwap();
    break;
  case named("A412"):
    as<uint32_t>(Output) = setMode(as<SetMode>(Input));
    break;
  case named("A472"):
    setPower(as<SetPower>(Input).on);
    break;
  case named("A441"):
    setPace(as<SetParameter>(Input));
    break;
  case named("A410"):
    if (as<uint32_t>(Input) != (It->builtIn ? 0 : 2)) {
      fail("another display chosen than the coprocessor has,", as<uint32_t>(Input));
    }
    break;
  case named("A411"):
  case named("A426"):
  case named("A449"):
  case named("A456"):
  case named("A457"):
  case named("A467"):
    break;
  default:
    fail("the display's coprocessor asked for what it is not to be,", name);
  }
  giveBack(kCommand, It->command, Output, outputSize);
  It->command = {};
}

// Returns from what has it finish starting.
void finish() {
  uint32_t nothing = 0;
  giveBack(kCallback, It->nested, &nothing, sizeof(nothing));
}

// A call that is part of answering a question of the coprocessor's.
void hearWithin(uint32_t name, uint32_t outputSize) {
  auto *asked = It->depth ? &It->callbacks[It->depth - 1] : nullptr;
  auto within = asked ? withinOf(asked->question->number) : nullptr;
  if (!within || (asked->called == 6) || (within->names[asked->called] != name)) {
    fail("the display's coprocessor called while it waits for an answer, for", name);
  }
  ++asked->called;
  if (name == named("A000")) {
    begin(kFinishing, sizeof(kFinishing) / sizeof(kFinishing[0]), [] {
      It->builtIn ? begin(kDescribing, sizeof(kDescribing) / sizeof(kDescribing[0]), finish)
                  : finish();
    });
    return;
  }
  clear(Output, sizeof(Output));
  giveBack(kCallback, It->nested, Output, outputSize);
}

void hearCall(uint32_t context, uint64_t offset, uint64_t length) {
  CallHeader header;
  reach(It->own, kOwnStream, It->shared + offset, &header, sizeof(header), false);
  auto name = (uint32_t{static_cast<uint8_t>(header.name[3])} << 24) |
              (uint32_t{static_cast<uint8_t>(header.name[2])} << 16) |
              (uint32_t{static_cast<uint8_t>(header.name[1])} << 8) |
              static_cast<uint8_t>(header.name[0]);
  const Function *function = nullptr;
  for (const auto &each : kFunctions) {
    if (each.name == name) {
      function = &each;
    }
  }
  if (!function || (header.inputSize != function->inputSize) ||
      (header.outputSize != function->outputSize) ||
      (length != sizeof(header) + header.inputSize + header.outputSize)) {
    fail("the display's coprocessor called for what it does not know, or in another size,", name);
  }
  auto at = It->shared + offset + sizeof(header);
  void *into = (name == named("A408")) ? static_cast<void *>(&Submitted) : Input;
  reach(It->own, kOwnStream, at, into, header.inputSize, false);

  Call call = {name, at + header.inputSize};
  if (context == kCallback) {
    It->nested = call;
    hearWithin(name, header.outputSize);
  } else if ((context == kCommand) && !It->command.name) {
    It->command = call;
    hearCommand(name, header.outputSize);
  } else {
    fail("the display's coprocessor called before its last call returned, for", name);
  }
}

void hear(uint64_t message) {
  constexpr uint64_t kIntroduced = 0x40;
  checkStarts();
  if (!It->shared && ((message & 0xffff) == kIntroduced)) {
    It->shared = message >> 16;
    for (uint64_t at = 0; at < kSharedSize; at += Dart::kPageSize) {
      if (!It->own.maps(kOwnStream, It->shared + at)) {
        fail("the display's coprocessor told of memory it does not reach, at", It->shared + at);
      }
    }
    It->processor.say(1);
    return;
  }
  auto context = static_cast<uint32_t>(message >> 8) & 0xf;
  if (!It->shared || ((message & 0xf) != kCall)) {
    fail("the display's coprocessor told what it does not expect,", message);
  }
  if (!(message & kReturn)) {
    hearCall(context, (message >> 16) & 0xffff, message >> 32);
  } else if (context == kCallback) {
    hearAnswer();
  } else if ((context == kNotice) && It->noticeCount) {
    if (const auto &told = It->notices[It->firstNotice]; told.question == &kPlugged) {
      It->announced = told.value;
    }
    It->firstNotice = (It->firstNotice + 1) % kMostNotices;
    if (--It->noticeCount) {
      notifyNext();
    }
  } else {
    fail("the display's coprocessor told of a return from nothing,", message);
  }
}

bool within(uint64_t address, uint64_t base) {
  return (address >= base) && (address < base + kBlockSize);
}

// Whose registers an address is among, or null.
Unit *unitAt(uint64_t address) {
  auto has = [address](const Unit &unit) {
    return within(address, unit.mailbox) || within(address, unit.ownUnit) ||
           within(address, unit.displayUnit);
  };
  return has(Panel) ? &Panel : has(Port) ? &Port : nullptr;
}
} // namespace

void initializeDisplay(uint64_t screen, bool plugged) {
  Screen = screen;
  if (!screen) {
    return;
  }
  for (size_t i = 0; i < kStarts; ++i) {
    auto &start = Starts[i];
    auto root = rootOf(i);
    auto table = root + Dart::kPageSize;
    clear(memoryAt(root, 2 * Dart::kPageSize), 2 * Dart::kPageSize);
    entryAt(root, start.slot) = Dart::entryFor(table);
    auto picture = (&start.unit == &Panel) && (start.dart == &Unit::display) &&
                   (start.stream == kPictureStream);
    auto from = screen + (picture ? 0 : kOwnMemory);
    auto pages = picture ? (uint64_t{kWidth} * 4 * kHeight + Dart::kPageSize - 1) / Dart::kPageSize
                         : kOwnPages;
    for (uint64_t page = 0; page < pages; ++page) {
      entryAt(table, page) = Dart::entryFor(from + page * Dart::kPageSize);
    }
    (start.unit.*start.dart).serve(start.stream, root);
  }
  Panel.own.lock();
  Panel.display.lock();
  Panel.processor.leaveAsleep();
  Port.processor.leaveAsleep();
  changePort(plugged);
}

bool isDisplay(uint64_t address) { return Screen && unitAt(address); }

uint64_t readDisplay(uint64_t address, bool wide) {
  Region region(DisplayLock);
  It = unitAt(address);
  needPower(It->domain, address);
  checkMailWidth(address, It->mailbox, wide);
  if (within(address, It->mailbox)) {
    return It->processor.readMailbox(address - It->mailbox);
  }
  return within(address, It->ownUnit) ? It->own.read(address - It->ownUnit)
                                      : It->display.read(address - It->displayUnit);
}

void writeDisplay(uint64_t address, uint64_t value, bool wide) {
  Region region(DisplayLock);
  It = unitAt(address);
  needPower(It->domain, address);
  checkMailWidth(address, It->mailbox, wide);
  if (within(address, It->mailbox)) {
    It->processor.writeMailbox(address - It->mailbox, value);
  } else if (within(address, It->ownUnit)) {
    It->own.write(address - It->ownUnit, static_cast<uint32_t>(value));
  } else {
    It->display.write(address - It->displayUnit, static_cast<uint32_t>(value));
  }
}

void drawDisplay() {
  Region region(DisplayLock);
  if (!Screen) {
    return;
  }
  const auto &shown = Panel.shown;
  if (Panel.taken) {
    clear(memoryAt(Screen, uint64_t{kWidth} * 4 * kHeight), uint64_t{kWidth} * 4 * kHeight);
  }
  for (uint32_t row = 0; Panel.taken && (row < shown.height); ++row) {
    static uint32_t pixels[kWidth];
    reach(Panel.display, kPictureStream, shown.address + uint64_t{row} * shown.stride, pixels,
          sizeof(pixels), false);
    for (auto &pixel : pixels) {
      if (shown.tenBits) {
        break;
      }
      auto widen = [&](uint32_t shift) {
        auto value = (pixel >> shift) & 0xff;
        return (value << 2) | (value >> 6);
      };
      pixel = (widen(16) << 20) | (widen(8) << 10) | widen(0);
    }
    copy(memoryAt(Screen + uint64_t{shown.top + row} * kWidth * 4, sizeof(pixels)), pixels,
         sizeof(pixels));
  }
  auto *drawn = static_cast<volatile uint64_t *>(memoryAt(Screen + kDrawn, sizeof(uint64_t)));
  asm volatile("dsb sy" ::: "memory");
  *drawn = *drawn + 1;
}

void changeMonitor(bool in) {
  Region region(DisplayLock);
  if (Screen) {
    changePort(in);
  }
}

void reachFromPort(uint64_t address, void *own, uint64_t size, bool write) {
  reach(Port.own, kOwnStream, address, own, size, write);
}

void sayFromPort(uint32_t endpoint, uint64_t message) { Port.processor.say(endpoint, message); }

void tellOfDisplay(bool there) {
  It = &Port;
  notify(kPlugged, there);
  if (there) {
    begin(kDescribing, sizeof(kDescribing) / sizeof(kDescribing[0]), [] {});
  }
}
} // namespace desktop::macmodel
