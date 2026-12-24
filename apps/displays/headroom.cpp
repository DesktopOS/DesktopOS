/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Trades backlight for picture
 *   Desktop Applications
 **********************************************************/
#include <algorithm>
#include <base/clock.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <device.capnp.h>
#include <device.rpc.h>
#include <display.capnp.h>
#include <display.rpc.h>
#include <display/color.h>
#include <display/edid.h>
#include <optional>
#include <poll.h>
#include <span>
#include <string>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <utility>

// headroom: raises the built-in panel's backlight while its display engine darkens the picture by
// the same factor, and back, so that what is on the screen should not seem to change. It shows by
// eye whether the light follows the backlight's duty cycle, and whether a change of the backlight
// can be hidden behind one of the picture. See services/color.md, The display engine.
//
// It goes to the display past the compositor, which owns both, and puts back the brightness it
// found and the conversion the compositor gives a display with the night light off and no profile
// (Screen::convertColor), so it is for a display in that state.
namespace {

using namespace std::chrono_literals;
using desktop::SystemCallError;
using desktop::base::MonotonicClock;
using desktop::display::color::Matrix;

// The share of its brightest that a backlight gives at level 0: the minimum in the XPS 13's VBT,
// which IntelGpu starts Output.setBrightness's levels from.
constexpr double kFloor = 6.0 / 255.0;
constexpr double kBrightestLevel = 65535;

constexpr double kLeastHeadroom = 1.1;
constexpr auto kLongestRamp = 5000ms;
constexpr auto kMostLead = 50ms;
constexpr double kMostCorrection = 0.5;

// How long each end is held while repeating.
constexpr auto kHold = 1500ms;

volatile sig_atomic_t interrupted = 0;

double lightOf(uint16_t level) { return kFloor + (1 - kFloor) * level / kBrightestLevel; }

uint16_t levelOf(double light) {
  auto share = std::clamp((light - kFloor) / (1 - kFloor), 0.0, 1.0);
  return static_cast<uint16_t>(std::lround(share * kBrightestLevel));
}

// Keys as they are typed, unechoed, until destroyed.
class RawTerminal {
public:
  RawTerminal() {
    if (tcgetattr(STDIN_FILENO, &saved_)) {
      return;
    }
    auto raw = saved_;
    raw.c_lflag &= ~(static_cast<tcflag_t>(ICANON) | static_cast<tcflag_t>(ECHO));
    raw_ = !tcsetattr(STDIN_FILENO, TCSANOW, &raw);
  }
  ~RawTerminal() {
    if (raw_) {
      tcsetattr(STDIN_FILENO, TCSANOW, &saved_);
    }
  }
  RawTerminal(const RawTerminal &) = delete;
  RawTerminal &operator=(const RawTerminal &) = delete;

  bool raw() const { return raw_; }

private:
  termios saved_{};
  bool raw_ = false;
};

// The next key within `wait` milliseconds, or forever where that is negative: nothing when none
// comes, and 'q' at the end of input or on a signal.
std::optional<char> key(int wait) {
  pollfd waiting{.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
  auto ready = poll(&waiting, 1, wait);
  if (interrupted || ((ready < 0) && (errno != EINTR))) {
    return 'q';
  }
  if (ready <= 0) {
    return std::nullopt;
  }
  char typed = 0;
  return read(STDIN_FILENO, &typed, 1) == 1 ? typed : 'q';
}

// The panel's backlight and conversion, set directly, with how long the calls take.
class Panel {
public:
  using Output = desktop::rpc::Output::Client;

  Panel(Output &output, const Matrix &matrix, uint16_t level)
      : output_(output), matrix_(matrix), level_(level) {}

  double light() const { return lightOf(level_); }

  // The backlight at `light` of its brightest.
  void backlight(double light) { send(levelOf(light)); }

  // The picture's linear light multiplied by `gain`.
  void picture(double gain) {
    auto request = output_.setColorRequest();
    auto transform = request.initTransform();
    transform.initDegamma().setSrgb();
    transform.initRegamma().setSrgb();
    auto numbers = transform.initMatrix(12);
    for (unsigned row = 0; row < 3; ++row) {
      for (unsigned column = 0; column < 3; ++column) {
        numbers.set(row * 4 + column, static_cast<float>(matrix_.rows[row][column] * gain));
      }
      numbers.set(row * 4 + 3, 0);
    }
    auto began = MonotonicClock::now();
    note(request.send().wait().status());
    slowestPicture_ = std::max(slowestPicture_, MonotonicClock::now() - began);
  }

  // Both as they were found.
  void restore() {
    send(level_);
    picture(1);
  }

  // The first call to fail since the last time this was asked, and the slowest of each kind.
  SystemCallError failure() { return std::exchange(failure_, SystemCallError::kSuccess); }
  std::chrono::nanoseconds slowestBacklight() { return std::exchange(slowestBacklight_, 0ns); }
  std::chrono::nanoseconds slowestPicture() { return std::exchange(slowestPicture_, 0ns); }

private:
  void send(uint16_t level) {
    auto request = output_.setBrightnessRequest();
    request.setLevel(level);
    auto began = MonotonicClock::now();
    note(request.send().wait().status());
    slowestBacklight_ = std::max(slowestBacklight_, MonotonicClock::now() - began);
  }

  void note(SystemCallError status) {
    if (failure_ == SystemCallError::kSuccess) {
      failure_ = status;
    }
  }

  Output &output_;
  Matrix matrix_;
  uint16_t level_;
  SystemCallError failure_ = SystemCallError::kSuccess;
  std::chrono::nanoseconds slowestBacklight_ = 0ns;
  std::chrono::nanoseconds slowestPicture_ = 0ns;
};

struct Settings {
  // What the backlight's light is multiplied by, and the picture divided by.
  double headroom = 2;
  std::chrono::milliseconds ramp = 1000ms;
  bool jump = false;
  // How long before the picture the backlight changes, or after it where negative.
  std::chrono::milliseconds lead = 0ms;
  // How much brighter than 1 / headroom the picture is left when raised, for a backlight whose
  // light rises less than its duty cycle does.
  double correction = 0;
};

// Moves from one end to the other, `raise` up or down. Each step changes the light by the same
// ratio, once a refresh of `frame`.
void move(Panel &panel, const Settings &settings, bool raise, std::chrono::nanoseconds frame) {
  auto place = [raise](double done) {
    auto held = std::clamp(done, 0.0, 1.0);
    return raise ? held : 1 - held;
  };
  auto light = [&](double done) {
    panel.backlight(panel.light() * std::pow(settings.headroom, place(done)));
  };
  auto gain = [&](double done) {
    panel.picture(std::pow((1 + settings.correction) / settings.headroom, place(done)));
  };

  if (settings.jump) {
    if (settings.lead >= 0ms) {
      light(1);
      std::this_thread::sleep_for(settings.lead);
      gain(1);
    } else {
      gain(1);
      std::this_thread::sleep_for(-settings.lead);
      light(1);
    }
    return;
  }

  auto start = MonotonicClock::now();
  auto lead = std::chrono::nanoseconds(settings.lead);
  auto ramp = std::chrono::duration<double>(settings.ramp);
  for (auto next = start;; next += frame) {
    auto since = MonotonicClock::now() - start;
    light((since + std::max(lead, 0ns)) / ramp);
    gain((since + std::max(-lead, 0ns)) / ramp);
    if ((since >= settings.ramp) || interrupted) {
      return;
    }
    std::this_thread::sleep_for(next + frame - MonotonicClock::now());
  }
}

void show(const Settings &settings, bool raised, bool repeating) {
  printf("\r\x1b[K%-6s  %.2fx  %s  lead %+lld ms  correction %+.1f%%%s",
         raised ? "raised" : "normal", settings.headroom,
         settings.jump ? "jump" : (std::to_string(settings.ramp.count()) + " ms").c_str(),
         static_cast<long long>(settings.lead.count()), settings.correction * 100,
         repeating ? "  repeating" : "");
  fflush(stdout);
}

int run(Panel &panel, std::chrono::nanoseconds frame) {
  auto most = 1 / panel.light();
  if (most < kLeastHeadroom) {
    fprintf(stderr, "headroom: the backlight is at its brightest. Lower the brightness first.\n");
    return 1;
  }
  RawTerminal terminal;
  if (!terminal.raw()) {
    fprintf(stderr, "headroom: needs a terminal.\n");
    return 1;
  }

  Settings settings;
  settings.headroom = std::min(settings.headroom, most);
  printf("Raises the backlight and darkens the picture to match. The screen should not change.\n"
         "Turn the night light off first.\n\n"
         "  space  raise or lower\n"
         "  a      repeat\n"
         "  j      jump or ramp\n"
         "  h H    less or more headroom (up to %.2fx at this brightness)\n"
         "  t T    shorter or longer ramp\n"
         "  l L    backlight later or earlier than the picture\n"
         "  c C    raised picture darker or brighter\n"
         "  q      quit\n\n",
         most);

  auto raised = false;
  auto repeating = false;
  auto status = 0;
  for (;;) {
    show(settings, raised, repeating);
    auto typed = key(repeating ? static_cast<int>(kHold.count()) : -1);
    if (typed == 'q') {
      break;
    }
    // Nothing typed is the time a repeating move holds, or a signal such as a resize's.
    auto moves = (typed == ' ') || (!typed && repeating);
    if (typed == 'a') {
      repeating = !repeating;
    } else if (typed == 'j') {
      settings.jump = !settings.jump;
    } else if (typed == 'h') {
      settings.headroom = std::max(settings.headroom - 0.1, kLeastHeadroom);
    } else if (typed == 'H') {
      settings.headroom = std::min(settings.headroom + 0.1, most);
    } else if (typed == 't') {
      settings.ramp = std::max(settings.ramp - 100ms, 100ms);
    } else if (typed == 'T') {
      settings.ramp = std::min(settings.ramp + 100ms, std::chrono::milliseconds(kLongestRamp));
    } else if (typed == 'l') {
      settings.lead = std::max(settings.lead - 1ms, -std::chrono::milliseconds(kMostLead));
    } else if (typed == 'L') {
      settings.lead = std::min(settings.lead + 1ms, std::chrono::milliseconds(kMostLead));
    } else if (typed == 'c') {
      settings.correction = std::max(settings.correction - 0.005, -kMostCorrection);
    } else if (typed == 'C') {
      settings.correction = std::min(settings.correction + 0.005, kMostCorrection);
    }

    if (moves) {
      raised = !raised;
      move(panel, settings, raised, frame);
    } else if (raised && ((typed == 'h') || (typed == 'H') || (typed == 'c') || (typed == 'C'))) {
      // Shown at once, so a correction can be tuned against the light it is for.
      auto ramped = std::exchange(settings.jump, true);
      move(panel, settings, true, frame);
      settings.jump = ramped;
    }
    if (auto failed = panel.failure(); failed != SystemCallError::kSuccess) {
      fprintf(stderr, "\nheadroom: the display refused a change (%ld).\n",
              static_cast<long>(failed));
      status = 1;
      break;
    }
  }

  if (raised) {
    move(panel, settings, false, frame);
  }
  panel.restore();
  auto milliseconds = [](std::chrono::nanoseconds time) { return time.count() / 1e6; };
  printf("\nSlowest backlight change %.2f ms, slowest picture change %.2f ms.\n",
         milliseconds(panel.slowestBacklight()), milliseconds(panel.slowestPicture()));
  return status;
}

int failed(const char *what, SystemCallError status) {
  if (status == SystemCallError::kAccessDenied) {
    fprintf(stderr, "headroom: not given the display. Run it from the launcher.\n");
  } else {
    fprintf(stderr, "headroom: %s failed (%ld).\n", what, static_cast<long>(status));
  }
  return 1;
}

int measure() {
  auto devices = desktop::base::openService("devices");
  if (!devices.ok()) {
    return failed("reaching the devices", devices.status());
  }
  desktop::base::rpc::Client registryTransport(devices.handles.service.take(),
                                               desktop::rpc::DeviceRegistry::kInterfaceId);
  desktop::rpc::DeviceRegistry::Client registry(registryTransport);
  auto opening = registry.openRequest();
  opening.setName("display/0");
  auto device = opening.send().wait();
  if (!device.ok()) {
    return failed("opening the display", device.status());
  }

  desktop::base::rpc::Client displayTransport(device.handles.device.take(),
                                              desktop::rpc::Display::kInterfaceId);
  desktop::rpc::Display::Client display(displayTransport);
  auto asking = display.outputsRequest();
  asking.setSince(0);
  auto listed = asking.send().wait();
  if (!listed.ok()) {
    return failed("listing the display's outputs", listed.status());
  }
  for (auto described : listed.results().getOutputs()) {
    if (!described.getBuiltIn() || !described.getLit() || !described.getColorTransform()) {
      continue;
    }
    auto reaching = display.outputRequest();
    reaching.setIdentifier(described.getIdentifier());
    auto reached = reaching.send().wait();
    if (!reached.ok()) {
      return failed("reaching the panel", reached.status());
    }
    desktop::base::rpc::Client transport(reached.handles.output.take(),
                                         desktop::rpc::Output::kInterfaceId);
    desktop::rpc::Output::Client output(transport);
    auto bright = output.brightnessRequest().send().wait();
    if (!bright.ok()) {
      return failed("asking for the backlight's brightness", bright.status());
    }

    // What the compositor has the engine convert: its own primaries on a wide display, which it
    // composes in, and otherwise sRGB.
    auto bytes = described.getEdid();
    auto edid = desktop::display::parseEdid(std::span(bytes.begin(), bytes.size()));
    auto color = desktop::display::color::characterize(edid ? &edid->color : nullptr,
                                                       described.getEmulated(), std::nullopt);
    auto matrix = desktop::display::color::wide(color)
                      ? std::optional(Matrix::identity())
                      : desktop::display::color::conversion(desktop::display::color::kSrgb, color);
    auto refresh = std::max(described.getMode().getRefreshMillihertz(), 30'000u);
    Panel panel(output, matrix.value_or(Matrix::identity()), bright.results().getLevel());
    return run(panel, std::chrono::nanoseconds(1'000'000'000'000ull / refresh));
  }
  fprintf(stderr, "headroom: no built-in panel here converts color.\n");
  return 1;
}
} // namespace

int main(int argc, char *[], char *[]) {
  if (argc > 1) {
    fprintf(stderr, "usage: headroom\n"
                    "Raises the built-in panel's backlight and darkens its picture to match.\n");
    return 2;
  }
  struct sigaction action{};
  action.sa_handler = [](int) { interrupted = 1; };
  for (auto number : {SIGINT, SIGHUP, SIGTERM}) {
    sigaction(number, &action, nullptr);
  }
  return measure();
}
