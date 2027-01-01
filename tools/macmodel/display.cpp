/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the built-in display
 *   Desktop Tools
 **********************************************************/
#include "display.h"

#include "../../drivers/appledcp/messages.h"
#include "coprocessor.h"
#include "dart.h"
#include "monitor.h"
#include "power.h"

namespace desktop::macmodel {
namespace {
using namespace apple_dcp;

// One processor at a time. Taken before the interrupt controller's, and after the input's.
Lock DisplayLock;

constexpr uint64_t kMailbox = 0x38bc08000;
constexpr uint64_t kOwnUnit = 0x38b30c000;
constexpr uint64_t kDisplayUnit = 0x38b304000;
constexpr uint64_t kBlockSize = 0x4000;
constexpr uint32_t kMailboxLine = 0x34d;
constexpr uint32_t kUnitLine = 0x335;
constexpr uint32_t kCallsEndpoint = 0x37;

// The coprocessor's own stream, and its DMA's and the display's at the other unit.
Dart Own(kUnitLine);
Dart Display(kUnitLine);
constexpr uint32_t kOwnStream = 0;
constexpr uint32_t kTransferStream = 4;
constexpr uint32_t kPictureStream = 0;

// The registers it reaches, and the one of the last of them it is told of.
struct Window {
  uint64_t address;
  uint64_t size;
};
constexpr Window kWindows[] = {{0x38a000000, 0x3000000},
                               {0x38b320000, 0x4000},
                               {0x38b344000, 0x4000},
                               {0x38b800000, 0x800000}};
constexpr Window kManager = {0x28e3d0000, 0x4000};
constexpr uint64_t kScratch = kManager.address + 0x988;

// The panel, and the modes it has, by the numbers the coprocessor gives them.
constexpr uint32_t kWidth = 3456;
constexpr uint32_t kHeight = 2234;
constexpr uint32_t kColor = 1;
constexpr uint32_t kSlowMode = 1;
constexpr uint32_t kFastMode = 2;

// After the boot loader's picture: what each stream starts with, and a count of the times the
// screen has been drawn.
constexpr uint64_t kTables = 0x1e00000;
constexpr uint64_t kOwnMemory = kTables + 6 * Dart::kPageSize;
constexpr uint64_t kOwnPages = 16;
constexpr uint64_t kDrawn = 0x1fffff8;
uint64_t Screen;

struct Start {
  Dart &unit;
  uint32_t stream;
  uint64_t slot;
};
Start Starts[] = {
    {Own, kOwnStream, 0}, {Display, kTransferStream, 1}, {Display, kPictureStream, 2}};

uint64_t rootOf(size_t start) { return Screen + kTables + start * 2 * Dart::kPageSize; }
uint64_t &entryAt(uint64_t table, uint64_t index) {
  return static_cast<uint64_t *>(memoryAt(table, Dart::kPageSize))[index];
}

void checkStarts() {
  for (size_t i = 0; i < 3; ++i) {
    if (entryAt(rootOf(i), Starts[i].slot) != Dart::entryFor(rootOf(i) + Dart::kPageSize)) {
      fail("the boot loader's entries in the display's IOMMUs changed, at", rootOf(i));
    }
  }
}

// Copies between memory a stream reaches and the model's.
void reach(Dart &unit, uint32_t stream, uint64_t address, void *own, uint64_t size, bool write) {
  for (auto *at = static_cast<uint8_t *>(own); size;) {
    uint64_t physical = 0;
    if (!unit.translate(stream, address, physical)) {
      fail("the display's coprocessor sent to memory it does not reach, at", address);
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
constexpr uint64_t kLongest = 0x1100;

void hear(uint64_t message);
constinit Coprocessor Processor(kMailboxLine, nullptr, hear, kCallsEndpoint);
uint64_t Shared;

struct CallHeader {
  char name[4];
  uint32_t inputSize;
  uint32_t outputSize;
};

constexpr uint32_t named(const char (&name)[5]) {
  return (uint32_t{static_cast<uint8_t>(name[0])} << 24) |
         (uint32_t{static_cast<uint8_t>(name[1])} << 16) |
         (uint32_t{static_cast<uint8_t>(name[2])} << 8) | static_cast<uint8_t>(name[3]);
}

// A question of its own: a function's number, how long what it takes and gives is, what it is asked
// with and what the answer has to be.
struct Question {
  uint32_t number;
  uint32_t inputSize;
  uint32_t outputSize;
  void (*ask)(uint8_t *input);
  void (*check)(uint8_t *output);
};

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
    {named("A445"), 0, 4},
    {named("A449"), 4, 4},
    {named("A456"), 0, 0},
    {named("A457"), 4, 4},
    {named("A463"), 0, 4},
    {named("A466"), 4, 0},
    {named("A467"), sizeof(AbortSwaps), kAbortSwapsOutput},
    {named("A472"), sizeof(SetPower), sizeof(PowerSet)},
};

// A question not answered yet, and how much of what it takes the driver has called.
struct Asked {
  const Question *question;
  uint64_t at;
  uint32_t called;
};
Asked Callbacks[2];
uint32_t Depth;

// The questions under way, and what to do after the last.
struct Run {
  const Question *questions;
  uint32_t count;
  void (*finished)();
};
Run Runs[2];
uint32_t RunCount;

// The driver's calls that have not returned.
struct Call {
  uint32_t name;
  uint64_t output;
};
Call Command;
Call Nested;

// What it says on its own account, in order.
struct Notice {
  const Question *question;
  uint32_t value;
};
constexpr uint32_t kMostNotices = 16;
Notice Notices[kMostNotices];
uint32_t FirstNotice;
uint32_t NoticeCount;

uint8_t Input[kLongest];
uint8_t Output[kLongest];

void send(uint32_t context, uint64_t part, uint64_t offset, const Question &question) {
  CallHeader header = {{static_cast<char>('0' + question.number % 10),
                        static_cast<char>('0' + question.number / 10 % 10),
                        static_cast<char>('0' + question.number / 100), 'D'},
                       question.inputSize,
                       question.outputSize};
  auto at = Shared + part + offset;
  reach(Own, kOwnStream, at, &header, sizeof(header), true);
  reach(Own, kOwnStream, at + sizeof(header), Input, question.inputSize, true);
  auto length = uint64_t{sizeof(header)} + question.inputSize + question.outputSize;
  Processor.say(kCall | (context << 8) | (offset << 16) | (length << 32));
}

// Puts the next question, or ends what they were for.
void proceed() {
  auto &run = Runs[RunCount - 1];
  if (!run.count) {
    --RunCount;
    run.finished();
    return;
  }
  const auto &question = *run.questions++;
  --run.count;
  clear(Input, sizeof(Input));
  if (question.ask) {
    question.ask(Input);
  }
  Callbacks[Depth] = {&question, Depth * uint64_t{0x2000}, 0};
  send(kCallback, kCallbacksAt, Callbacks[Depth++].at, question);
}

void begin(const Question *questions, size_t count, void (*finished)()) {
  Runs[RunCount++] = {questions, static_cast<uint32_t>(count), finished};
  proceed();
}

const Within *withinOf(uint32_t number) {
  for (const auto &each : kWithin) {
    if (each.number == number) {
      return &each;
    }
  }
  return nullptr;
}

void hearAnswer() {
  if (!Depth) {
    fail("the display's coprocessor answered when it asked nothing,", 0);
  }
  auto asked = Callbacks[--Depth];
  const auto &question = *asked.question;
  auto within = withinOf(question.number);
  if (within && ((asked.called < 6) && within->names[asked.called])) {
    fail("a question of the display's coprocessor answered without what is part of it,",
         question.number);
  }
  auto at = Shared + kCallbacksAt + asked.at + sizeof(CallHeader) + question.inputSize;
  clear(Output, sizeof(Output));
  reach(Own, kOwnStream, at, Output, question.outputSize, false);
  if (question.check) {
    question.check(Output);
  }
  proceed();
}

void notifyNext() {
  const auto &next = Notices[FirstNotice];
  clear(Input, sizeof(Input));
  as<uint32_t>(Input + ((next.question->number == 6) ? offsetof(FrameSync, light) : 0)) =
      next.value;
  send(kNotice, kNoticesAt, 0, *next.question);
}

void notify(const Question &question, uint32_t value) {
  if (NoticeCount == kMostNotices) {
    fail("notices of the display's coprocessor left unanswered,", question.number);
  }
  Notices[(FirstNotice + NoticeCount++) % kMostNotices] = {&question, value};
  if (NoticeCount == 1) {
    notifyNext();
  }
}

void giveBack(uint32_t context, const Call &call, const void *output, uint64_t size) {
  if (size) {
    reach(Own, kOwnStream, call.output, const_cast<void *>(output), size, true);
  }
  Processor.say(kCall | kReturn | (context << 8));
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
    if (!Own.translate(kOwnStream, address + at, physical) || (physical != window.address + at)) {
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
      const auto &window = kWindows[kIndex];
      if (mapped.failure || (mapped.physical != window.address) || (mapped.size != window.size)) {
        fail("the display's registers are not the ones its coprocessor asked for, but at",
             mapped.physical);
      }
      checkWindow(window, mapped.address);
    }};

// Memory it is given, which its DMA has to reach too. The second is given back.
constexpr uint64_t kAsked[] = {0x14000, 0x3000};
MemoryAllocated Given[2];

template <uint32_t kIndex>
constexpr Question kAllocate = {
    451, sizeof(AllocateMemory), sizeof(MemoryAllocated),
    [](uint8_t *input) { as<AllocateMemory>(input).size = kAsked[kIndex]; },
    [](uint8_t *output) {
      auto &given = Given[kIndex];
      given = as<MemoryAllocated>(output);
      if (!given.memory || (given.size < kAsked[kIndex]) ||
          (kIndex && (given.memory == Given[0].memory))) {
        fail("the display's coprocessor was not given the memory it asked for, but number",
             given.memory);
      }
      for (uint64_t at = 0; at < given.size; at += 0x1000) {
        auto wrote = given.address + at;
        uint64_t read = 0;
        reach(Own, kOwnStream, wrote, &wrote, sizeof(wrote), true);
        reach(Display, kTransferStream, given.address + at, &read, sizeof(read), false);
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
    {112, 0, 4, nullptr, yes},
    {113, 0, 4, nullptr, yes},
    {576, 84, 76, [](uint8_t *input) { as<uint32_t>(input) = 1; }, nullptr},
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
void describeMode(uint32_t identifier, uint32_t rate) {
  putNamed(6);
  putNumber("ID", identifier);
  putNumber("Score", identifier);
  putName("IsPreferred");
  put(11, identifier == kSlowMode);
  putName("HorizontalAttributes");
  putNamed(1);
  putNumber("Active", kWidth);
  putName("VerticalAttributes");
  putNamed(2);
  putNumber("Active", kHeight);
  putNumber("PreciseSyncRate", rate << 16);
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
  putListed(2);
  describeMode(kSlowMode, 60);
  describeMode(kFastMode, 120);
}

// Asked while it finishes starting, which is part of answering another.
constexpr Question kFinishing[] = {
    {3, 4, sizeof(Bandwidth), nullptr,
     [](uint8_t *output) {
       if (auto scratch = as<Bandwidth>(output).scratch; scratch != kScratch) {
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
     [](uint8_t *input) { as<MapForDma>(input).memory = Given[0].memory; },
     [](uint8_t *output) {
       const auto &mapped = as<MappedForDma>(output);
       if (mapped.failure || (mapped.address != Given[0].address)) {
         fail("the display's DMA was not given the memory it is to use, but", mapped.address);
       }
     }},
    kAllocate<1>,
    {454, 4, 4, [](uint8_t *input) { as<uint32_t>(input) = Given[1].memory; },
     [](uint8_t *output) {
       yes(output);
       if (Own.maps(kOwnStream, Given[1].address) ||
           Display.maps(kTransferStream, Given[1].address) ||
           Display.maps(kPictureStream, Given[1].address)) {
         fail("memory the display's coprocessor gave back is still in its reach, at",
              Given[1].address);
       }
     }},
    {209, 0, 8, nullptr, nullptr},
    {582, 8, 4, nullptr, yes},
    {126, 4, 4,
     [](uint8_t *input) {
       describeModes();
       as<uint32_t>(input) = AttributesLength;
     },
     yes},
    {127, sizeof(AttributesPart), 4,
     [](uint8_t *input) {
       auto &part = as<AttributesPart>(input);
       copy(part.data, Attributes, AttributesLength);
       part.length = AttributesLength;
     },
     yes},
    {128, sizeof(AttributesEnd), 4,
     [](uint8_t *input) { say(as<AttributesEnd>(input).key, "TimingElements"); }, yes},
};

/**********************************************************
 *   The display
 **********************************************************/

constexpr Question kPlugged = {576, 84, 76, nullptr, nullptr};
constexpr Question kShown = {589, 1776, 0, nullptr, nullptr};
constexpr Question kSync = {6, sizeof(FrameSync), 28, nullptr, nullptr};

bool Started;

// Whether the panel is on, whether the driver knows that it is, and whether it has a mode.
bool On = true;
bool Announced = true;
bool Lit;

uint32_t SwapNumber;
SubmitSwap Submitted;

// The picture on the screen, once it is not the boot loader's.
struct Picture {
  uint64_t address;
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  uint32_t top;
};
Picture Shown;
bool Taken;

void takePicture() {
  const auto &swap = Submitted.swap;
  const auto &surface = Submitted.surfaces[0];
  const auto &source = swap.source[0];
  const auto &place = swap.destination[0];
  Picture picture = {Submitted.addresses[0], source.width, source.height, surface.stride, place.y};
  if (source.x || source.y || place.x || (place.width != source.width) ||
      (place.height != source.height) || (source.width != kWidth) || (place.y > kHeight) ||
      (source.height > kHeight - place.y)) {
    fail("a picture that does not fit the display, high", source.height);
  }
  if ((surface.format != kFormatBgra) || (surface.width != picture.width) ||
      (surface.height != picture.height) || (surface.stride < picture.width * 4) ||
      (surface.stride % 64) || (surface.size != surface.stride * surface.height) ||
      (surface.planes[0].stride != surface.stride) || (surface.planeCount != 1)) {
    fail("a picture that is not as it says, with rows of", surface.stride);
  }
  for (uint64_t at = 0; at < surface.size; at += Dart::kPageSize) {
    uint64_t physical = 0;
    if (!Display.translate(kPictureStream, picture.address + at, physical)) {
      fail("a picture the display does not reach, at", picture.address + at);
    }
  }
  Shown = picture;
  Taken = true;
}

void takeSwap() {
  const auto &swap = Submitted.swap;
  constexpr uint32_t kFraction = 28;
  if (!On || !Lit) {
    fail("a picture for a display that is off,", swap.identifier);
  }
  if ((swap.identifier != SwapNumber) || (swap.enabled != swap.completed)) {
    fail("a picture that was not begun,", swap.identifier);
  }
  if (swap.enabled & 1) {
    if (Submitted.addresses[0] && !Submitted.surfaceNull[0]) {
      takePicture();
    } else {
      Shown = {};
      Taken = true;
    }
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

void setPower(bool on) {
  if (on == On) {
    return;
  }
  On = on;
  Lit = Announced = false;
  Shown = {};
  notify(kPlugged, on);
}

uint32_t setMode(const SetMode &mode) {
  if (!On || !Announced) {
    fail("a mode chosen before the display said what it has,", mode.timing);
  }
  if ((mode.color != kColor) || ((mode.timing != kSlowMode) && (mode.timing != kFastMode))) {
    fail("a mode the display does not have,", mode.timing);
  }
  Lit = true;
  return 0;
}

void hearCommand(uint32_t name, uint32_t outputSize) {
  clear(Output, sizeof(Output));
  if ((name != named("A401")) != Started) {
    fail("the display's coprocessor started twice, or not before it is used, by", name);
  }
  switch (name) {
  case named("A401"):
    begin(kStarting, sizeof(kStarting) / sizeof(kStarting[0]), [] {
      Started = true;
      uint32_t started = 1;
      giveBack(kCommand, Command, &started, sizeof(started));
      Command = {};
    });
    return;
  case named("A407"):
    as<StartedSwap>(Output).identifier = ++SwapNumber;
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
  case named("A410"):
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
  giveBack(kCommand, Command, Output, outputSize);
  Command = {};
}

// A call that is part of answering a question of the coprocessor's.
void hearWithin(uint32_t name, uint32_t outputSize) {
  auto *asked = Depth ? &Callbacks[Depth - 1] : nullptr;
  auto within = asked ? withinOf(asked->question->number) : nullptr;
  if (!within || (asked->called == 6) || (within->names[asked->called] != name)) {
    fail("the display's coprocessor called while it waits for an answer, for", name);
  }
  ++asked->called;
  if (name == named("A000")) {
    begin(kFinishing, sizeof(kFinishing) / sizeof(kFinishing[0]), [] {
      uint32_t nothing = 0;
      giveBack(kCallback, Nested, &nothing, sizeof(nothing));
    });
    return;
  }
  clear(Output, sizeof(Output));
  giveBack(kCallback, Nested, Output, outputSize);
}

void hearCall(uint32_t context, uint64_t offset, uint64_t length) {
  CallHeader header;
  reach(Own, kOwnStream, Shared + offset, &header, sizeof(header), false);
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
  auto at = Shared + offset + sizeof(header);
  void *into = (name == named("A408")) ? static_cast<void *>(&Submitted) : Input;
  reach(Own, kOwnStream, at, into, header.inputSize, false);

  Call call = {name, at + header.inputSize};
  if (context == kCallback) {
    Nested = call;
    hearWithin(name, header.outputSize);
  } else if ((context == kCommand) && !Command.name) {
    Command = call;
    hearCommand(name, header.outputSize);
  } else {
    fail("the display's coprocessor called before its last call returned, for", name);
  }
}

void hear(uint64_t message) {
  constexpr uint64_t kIntroduced = 0x40;
  checkStarts();
  if (!Shared && ((message & 0xffff) == kIntroduced)) {
    Shared = message >> 16;
    for (uint64_t at = 0; at < kSharedSize; at += Dart::kPageSize) {
      if (!Own.maps(kOwnStream, Shared + at)) {
        fail("the display's coprocessor told of memory it does not reach, at", Shared + at);
      }
    }
    Processor.say(1);
    return;
  }
  auto context = static_cast<uint32_t>(message >> 8) & 0xf;
  if (!Shared || ((message & 0xf) != kCall)) {
    fail("the display's coprocessor told what it does not expect,", message);
  }
  if (!(message & kReturn)) {
    hearCall(context, (message >> 16) & 0xffff, message >> 32);
  } else if (context == kCallback) {
    hearAnswer();
  } else if ((context == kNotice) && NoticeCount) {
    if (const auto &told = Notices[FirstNotice]; told.question == &kPlugged) {
      Announced = told.value;
    }
    FirstNotice = (FirstNotice + 1) % kMostNotices;
    if (--NoticeCount) {
      notifyNext();
    }
  } else {
    fail("the display's coprocessor told of a return from nothing,", message);
  }
}

bool within(uint64_t address, uint64_t base) {
  return (address >= base) && (address < base + kBlockSize);
}
} // namespace

void initializeDisplay(uint64_t screen) {
  Screen = screen;
  if (!screen) {
    return;
  }
  for (size_t i = 0; i < 3; ++i) {
    auto root = rootOf(i);
    auto table = root + Dart::kPageSize;
    clear(memoryAt(root, 2 * Dart::kPageSize), 2 * Dart::kPageSize);
    entryAt(root, Starts[i].slot) = Dart::entryFor(table);
    auto picture = &Starts[i].unit == &Display && (Starts[i].stream == kPictureStream);
    auto from = screen + (picture ? 0 : kOwnMemory);
    auto pages = picture ? (uint64_t{kWidth} * 4 * kHeight + Dart::kPageSize - 1) / Dart::kPageSize
                         : kOwnPages;
    for (uint64_t page = 0; page < pages; ++page) {
      entryAt(table, page) = Dart::entryFor(from + page * Dart::kPageSize);
    }
    Starts[i].unit.serve(Starts[i].stream, root);
  }
  Own.lock();
  Display.lock();
  Processor.leaveAsleep();
}

bool isDisplay(uint64_t address) {
  return Screen &&
         (within(address, kMailbox) || within(address, kOwnUnit) || within(address, kDisplayUnit));
}

uint64_t readDisplay(uint64_t address, bool wide) {
  Region region(DisplayLock);
  needPower(kDisplay, address);
  checkMailWidth(address, kMailbox, wide);
  if (within(address, kMailbox)) {
    return Processor.readMailbox(address - kMailbox);
  }
  return within(address, kOwnUnit) ? Own.read(address - kOwnUnit)
                                   : Display.read(address - kDisplayUnit);
}

void writeDisplay(uint64_t address, uint64_t value, bool wide) {
  Region region(DisplayLock);
  needPower(kDisplay, address);
  checkMailWidth(address, kMailbox, wide);
  if (within(address, kMailbox)) {
    Processor.writeMailbox(address - kMailbox, value);
  } else if (within(address, kOwnUnit)) {
    Own.write(address - kOwnUnit, static_cast<uint32_t>(value));
  } else {
    Display.write(address - kDisplayUnit, static_cast<uint32_t>(value));
  }
}

void drawDisplay() {
  Region region(DisplayLock);
  if (!Screen) {
    return;
  }
  if (Taken) {
    clear(memoryAt(Screen, uint64_t{kWidth} * 4 * kHeight), uint64_t{kWidth} * 4 * kHeight);
  }
  for (uint32_t row = 0; Taken && (row < Shown.height); ++row) {
    static uint32_t pixels[kWidth];
    reach(Display, kPictureStream, Shown.address + uint64_t{row} * Shown.stride, pixels,
          sizeof(pixels), false);
    for (auto &pixel : pixels) {
      auto widen = [&](uint32_t shift) {
        auto value = (pixel >> shift) & 0xff;
        return (value << 2) | (value >> 6);
      };
      pixel = (widen(16) << 20) | (widen(8) << 10) | widen(0);
    }
    copy(memoryAt(Screen + uint64_t{Shown.top + row} * kWidth * 4, sizeof(pixels)), pixels,
         sizeof(pixels));
  }
  auto *drawn = static_cast<volatile uint64_t *>(memoryAt(Screen + kDrawn, sizeof(uint64_t)));
  asm volatile("dsb sy" ::: "memory");
  *drawn = *drawn + 1;
}
} // namespace desktop::macmodel
