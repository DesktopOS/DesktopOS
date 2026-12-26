/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Display codec tests on a simulated one
 *   Desktop Drivers
 **********************************************************/
#include "displaycodec.h"

#include <array>
#include <base/executor.h>
#include <cstdio>
#include <map>
#include <optional>
#include <stdexcept>
#include <vector>

// A display codec laid out as Tiger Lake's and later are, four converters and nine pins of up to
// four monitors, which keeps what it is told, and what the driver leaves it with.
using namespace desktop;
using namespace desktop::intelaudio;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("display codec: %s\n", what);
    ++failures;
  }
}

class Codec final : public DisplayCodec::Link {
public:
  static constexpr std::array<uint8_t, 4> kConverters = {0x3, 0x5, 0x7, 0x9};
  static constexpr std::array<uint8_t, 9> kPins = {0x4, 0x6, 0x8, 0xa, 0xb, 0xc, 0xd, 0xe, 0xf};
  static constexpr unsigned kDevices = 4;

  uint32_t identity = 0x80862823;
  uint8_t vendor = 0;
  bool awake = false;
  struct Converter {
    uint8_t stream = 0;
    uint16_t format = 0;
    uint32_t digital = 0x00020000;
    uint8_t channels = 0;
  };
  struct Pin {
    unsigned device = 0;
    std::array<uint8_t, kDevices> selection{};
    uint8_t control = 0;
    uint16_t amplifier = 0x80;
    std::array<uint8_t, 8> slots{};
    std::array<uint8_t, 32> info{};
    unsigned infoIndex = 0;
    uint8_t sending = 0;
  };
  std::map<uint8_t, Converter> converters;
  std::map<uint8_t, Pin> pins;
  // Whether a verb reached a pin or converter while the codec was down or did not show it.
  bool early = false;

  void reset() {
    vendor = 0;
    awake = false;
    converters.clear();
    pins.clear();
    for (auto node : kConverters)
      converters[node] = {};
    for (auto node : kPins)
      pins[node] = {};
  }

  base::Async<uint32_t> send(uint8_t node, uint16_t verb, uint16_t payload) override {
    co_return answer(node, verb, payload);
  }
  base::Async<bool> pause(uint64_t) override { co_return true; }

private:
  uint32_t answer(uint8_t node, uint16_t verb, uint16_t payload) {
    if (!node)
      return verb != 0xf00 ? 0 : !payload ? identity : payload == 4 ? 0x00010001 : 0;
    if (node == 1)
      return group(verb, payload);
    if (node == 2) {
      if (verb == 0x781)
        vendor = static_cast<uint8_t>(payload);
      return verb == 0xf81 ? vendor : verb == 0xf00 && payload == 9 ? 0x00f00000 : 0;
    }
    if (!awake || !(vendor & 1))
      early = true;
    if (converters.contains(node))
      return converter(converters[node], verb, payload);
    return pins.contains(node) ? pin(pins[node], verb, payload) : 0;
  }
  uint32_t group(uint16_t verb, uint16_t payload) {
    if (verb == 0x705)
      awake = !payload;
    if (verb == 0xf05)
      return awake ? 0 : 0x33;
    return verb != 0xf00 ? 0 : payload == 5 ? 1 : payload == 4 ? 0x0002000e : 0;
  }
  uint32_t converter(Converter &state, uint16_t verb, uint16_t payload) {
    switch (verb >> 8 == 2 ? 0x200 : verb) {
    case 0x200:
      state.format = payload;
      break;
    case 0x706:
      state.stream = static_cast<uint8_t>(payload);
      break;
    case 0x70d:
      state.digital = (state.digital & ~0xffu) | payload;
      break;
    case 0x73e:
      state.digital = (state.digital & ~0xff0000u) | uint32_t{payload} << 16;
      break;
    case 0x72d:
      state.channels = static_cast<uint8_t>(payload);
      break;
    case 0xf0d:
      return state.digital;
    case 0xf00:
      return payload == 9 ? 0x00000600 | 1u << 5 : 0;
    default:
      break;
    }
    return 0;
  }
  uint32_t pin(Pin &state, uint16_t verb, uint16_t payload) {
    switch (verb) {
    case 0x300:
      state.amplifier = payload;
      break;
    case 0x701:
      state.selection[state.device] = static_cast<uint8_t>(payload);
      break;
    case 0xf01:
      return state.selection[state.device];
    case 0x707:
      state.control = static_cast<uint8_t>(payload);
      break;
    case 0x730:
      state.infoIndex = payload & 0x1f;
      break;
    case 0x731:
      state.info[state.infoIndex++ % state.info.size()] = static_cast<uint8_t>(payload);
      break;
    case 0x732:
      state.sending = static_cast<uint8_t>(payload);
      break;
    case 0x734:
      state.slots[payload & 7] = static_cast<uint8_t>(payload >> 4);
      break;
    case 0x735:
      check("a monitor is selected that the pin has", payload < kDevices);
      state.device = payload % kDevices;
      break;
    case 0xf09:
      return 0x80000000;
    case 0xf02: // the converters, in order
      return 0x09070503;
    case 0xf00:
      return payload == 0x9    ? 0x00400600 | 1u << 2 | 1u << 8
             : payload == 0xc  ? (1u << 7) | (1u << 24) | 0x10
             : payload == 0xe  ? 4
             : payload == 0x15 ? kDevices - 1
                               : 0;
    default:
      break;
    }
    return 0;
  }
};

// Runs a coroutine that never truly waits, and whether it finished without throwing.
template <typename Value>
bool run(base::Executor &executor, base::Async<Value> work, std::optional<Value> *into = nullptr) {
  bool finished = false, threw = false;
  executor.spawn([](base::Async<Value> &work, bool &finished, bool &threw,
                    std::optional<Value> *into) -> base::Task {
    try {
      auto value = co_await work;
      if (into)
        *into = value;
    } catch (const std::exception &) {
      threw = true;
    }
    finished = true;
  }(work, finished, threw, into));
  executor.run([&] { return finished; });
  return finished && !threw;
}

// What `pin` is left with to play the link's stream `tag`.
void checkPlaying(Codec &codec, uint8_t pin, uint8_t tag) {
  auto &state = codec.pins[pin];
  auto selection = state.selection[0];
  check("the pin takes a converter it has", selection < Codec::kConverters.size());
  auto &converter = codec.converters[Codec::kConverters[selection % Codec::kConverters.size()]];
  check("which takes the stream and its format",
        converter.stream == tag << 4 && converter.format == 0x31 && converter.channels == 1);
  check("as sound", (converter.digital & 0xff) == 1 && !(converter.digital & 0xf0000));
  check("the pin is on and heard", state.control == 0x40 && state.amplifier == 0xb000);
  check("two channels are in its first two slots",
        state.slots == std::array<uint8_t, 8>{0, 1, 0xf, 0xf, 0xf, 0xf, 0xf, 0xf});
  constexpr std::array<uint8_t, 9> kInfo = {0x84, 0x1b, 0x44, 1, 0, 0, 0, 0, 0};
  check("and its InfoFrame says so",
        std::equal(kInfo.begin(), kInfo.end(), state.info.begin()) && state.sending == 0xc0);
  for (auto &[node, other] : codec.pins) {
    check("each pin's first monitor is left selected", !other.device);
    for (unsigned device = 0; device < Codec::kDevices; ++device)
      check("no other pin has its converter",
            (node == pin && !device) || other.selection[device] != selection);
  }
}
} // namespace

int main() {
  base::Executor executor;
  Codec link;
  link.reset();
  DisplayCodec codec(link);
  check("the codec starts", run(executor, codec.start()));
  check("shown whole and up before its widgets are used", link.vendor == 3 && !link.early);
  check("it has the USB-C ports' pins", codec.has(3) && codec.has(4) && !codec.has(9));

  check("the first USB-C port plays", run(executor, codec.play(3, 2)));
  checkPlaying(link, 0xa, 2);
  std::optional<DisplayCodec::Sense> sense;
  check("its pin senses", run(executor, codec.sense(3), &sense));
  check("a monitor", sense && sense->pin == 0xa && sense->converter == 3 && sense->sense);
  check("it stops", run(executor, codec.stop()));
  check("silent", !link.converters[3].stream && !link.pins[0xa].control);
  check("the second plays", run(executor, codec.play(4, 2)));
  checkPlaying(link, 0xb, 2);
  check("and again as it is lit anew", run(executor, codec.play(4, 2)));
  checkPlaying(link, 0xb, 2);
  check("a port without a pin does not", !run(executor, codec.play(9, 2)));
  check("it sleeps", run(executor, codec.sleep()) && !link.awake);

  // After the link went down.
  link.reset();
  check("it starts again", run(executor, codec.start()) && !link.early);
  check("and plays", run(executor, codec.play(3, 2)));
  checkPlaying(link, 0xa, 2);

  link.reset();
  link.identity = 0x1002aa01;
  check("another codec is refused", !run(executor, codec.start()));
  if (failures) {
    printf("%d display codec check(s) failed.\n", failures);
    return 1;
  }
  return 0;
}
