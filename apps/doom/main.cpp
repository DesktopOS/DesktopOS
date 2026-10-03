#include "audio.h"
#include <algorithm>
#include <array>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <drawing/raster.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkSamplingOptions.h>
#include <keyboard.capnp.h>
#include <vector>
#include <window/window.h>

extern "C" {
#include "desktop.h"
#include "doomgeneric.h"
#include "doomkeys.h"
#include "i_system.h"
#include "m_controls.h"
}

namespace desktop::doom {

static uint64_t milliseconds() {
  uint64_t seconds = 0, nanos = 0;
  base::check(base::clockGet(kSystemCallClockMonotonic, &seconds, &nanos));
  return seconds * 1000 + nanos / 1000000;
}

static unsigned char translate(Key key) {
  if (key >= Key::A && key <= Key::Z) {
    return 'a' + static_cast<unsigned>(key) - static_cast<unsigned>(Key::A);
  }
  if (key >= Key::DIGIT0 && key <= Key::DIGIT9) {
    return '0' + static_cast<unsigned>(key) - static_cast<unsigned>(Key::DIGIT0);
  }
  switch (key) {
  case Key::UP:
    return KEY_UPARROW;
  case Key::DOWN:
    return KEY_DOWNARROW;
  case Key::LEFT:
    return KEY_LEFTARROW;
  case Key::RIGHT:
    return KEY_RIGHTARROW;
  case Key::LEFT_CONTROL:
  case Key::RIGHT_CONTROL:
    return KEY_RCTRL;
  case Key::LEFT_SHIFT:
  case Key::RIGHT_SHIFT:
    return KEY_RSHIFT;
  case Key::LEFT_ALT:
  case Key::RIGHT_ALT:
    return KEY_RALT;
  case Key::SPACE:
    return ' ';
  case Key::ESCAPE:
    return KEY_ESCAPE;
  case Key::ENTER:
    return KEY_ENTER;
  case Key::TAB:
    return KEY_TAB;
  case Key::BACKSPACE:
    return KEY_BACKSPACE;
  case Key::COMMA:
    return ',';
  case Key::PERIOD:
    return '.';
  case Key::MINUS:
    return '-';
  case Key::EQUAL:
    return '=';
  case Key::GRAVE:
    return '`';
  case Key::LEFT_BRACKET:
    return '[';
  case Key::RIGHT_BRACKET:
    return ']';
  case Key::BACKSLASH:
    return '\\';
  case Key::SEMICOLON:
    return ';';
  case Key::APOSTROPHE:
    return '\'';
  case Key::SLASH:
    return '/';
  case Key::CAPS_LOCK:
    return KEY_CAPSLOCK;
  case Key::HOME:
    return KEY_HOME;
  case Key::END:
    return KEY_END;
  case Key::INSERT:
    return KEY_INS;
  case Key::DELETE:
    return KEY_DEL;
  case Key::PAGE_UP:
    return KEY_PGUP;
  case Key::PAGE_DOWN:
    return KEY_PGDN;
  default:
    return 0;
  }
}

// Doom runs outside the executor. Its synchronous platform hooks run the executor until their
// operation completes; input and configuration watches share those waits. Nothing calls a Doom
// entry point from a coroutine, and no hook nests Executor::run.
class Application {
public:
  explicit Application(uint32_t limit) : frameLimit_(limit), started_(milliseconds()) {}

  void init() {
    if (!executor_.valid() || !DG_ScreenBuffer) {
      base::logError("Doom: could not allocate the executor or screen buffer.");
      std::exit(1);
    }
    pump(open());
  }

  void draw() {
    if (!quitting_) {
      pump(present());
    }
  }

  void sleep(uint32_t ms) {
    if (!quitting_) {
      pump(wait(ms));
    }
  }

  uint32_t ticks() const { return static_cast<uint32_t>(milliseconds() - started_); }
  bool quitting() const { return quitting_; }
  int result() const { return result_; }

  bool openSound(bool prefix) {
    soundOpened_ = false;
    pump(initSound(prefix));
    return soundOpened_;
  }

  void closeSound() { pump(shutdownSound()); }

  void capture(bool enabled) {
    if (enabled != mouseWanted_) {
      mouseWanted_ = enabled;
      retryCapture_ = true;
    }
    if (!quitting_ && retryCapture_ && (!enabled || focused_)) {
      retryCapture_ = false;
      pump(setCapture(enabled));
    }
  }

  int mouse(int *buttons, int *dx, int *dy) {
    MouseEvent event;
    if (!mouse_.empty()) {
      event = mouse_.front();
      mouse_.pop_front();
      deliveredButtons_ = event.buttons;
    } else {
      event.buttons = captured_ ? mouseButtons_ : 0;
      deliveredButtons_ = event.buttons;
    }
    *buttons = event.buttons;
    *dx = event.dx;
    *dy = -event.dy; // Doom's forward axis points up.
    return 1;
  }

  int key(int *pressed, unsigned char *key) {
    if (keys_.empty()) {
      return 0;
    }
    const auto event = keys_.front();
    keys_.pop_front();
    *pressed = event.pressed;
    *key = event.key;
    delivered_[event.key] = event.pressed;
    return 1;
  }

  void close() {
    quitting_ = true;
    sound_.cancel();
    window_.stop();
    timer_.close();
    executor_.stop();
    executor_.drain();
    window_.close();
    if (frames_) {
      base::logInfo("Doom: presented %u frames.", frames_);
    }
  }

private:
  base::Task initSound(bool prefix) {
    soundOpened_ = co_await sound_.open(prefix);
    complete();
  }

  base::Task shutdownSound() {
    (void)co_await sound_.shutdown();
    complete();
  }

  struct KeyEvent {
    unsigned char key;
    bool pressed;
  };
  struct MouseEvent {
    int buttons = 0;
    int dx = 0;
    int dy = 0;
  };

  void clearMouse() {
    mouse_.clear();
    mouseButtons_ = 0;
    if (deliveredButtons_) {
      mouse_.push_back({});
    }
  }

  base::Task setCapture(bool enabled) {
    (void)co_await window_.setRelativePointer(enabled);
    complete();
  }

  void pump(base::Task task) {
    completed_ = false;
    executor_.spawn(task);
    executor_.run();
    if (!completed_) {
      base::logError("Doom: executor stopped before completing an operation.");
      std::exit(1);
    }
    if (result_) {
      std::exit(result_);
    }
  }

  void complete() {
    completed_ = true;
    executor_.stop();
  }

  void requestQuit() {
    quitting_ = true;
    window_.stop();
    timer_.close();
    // The current presentation/open RPC or timer wait is canceled and finishes pump(). Keep
    // running until that continuation returns, rather than leaving its frame suspended.
  }

  void fail(const char *message) {
    base::logError("Doom: %s", message);
    result_ = 1;
    requestQuit();
  }

  void releaseKeys() {
    keys_.clear();
    physical_.fill(false);
    held_.fill(0);
    // Release what the engine actually consumed, including keys whose release was lost.
    for (size_t i = 0; i < delivered_.size(); ++i) {
      if (delivered_[i]) {
        keys_.push_back({static_cast<unsigned char>(i), false});
      }
    }
  }

  base::Task open() {
    if (!co_await window_.open("Doom")) {
      fail("could not open a window.");
    } else if (!quitting_) {
      // Remember a useful size if the user floats the initially tiled window.
      if (!co_await window_.setSize(960, 720) && !quitting_) {
        fail("could not request the window size.");
      }
      if (!quitting_) {
        executor_.spawn(input());
        executor_.spawn(configure());
      }
    }
    complete();
  }

  base::Task input() {
    std::vector<window::Event> events;
    while (!quitting_) {
      if (!co_await window_.input(events)) {
        if (!quitting_) {
          fail("input disconnected.");
        }
        co_return;
      }
      for (const auto &event : events) {
        if (event.kind == window::Input::kClose) {
          requestQuit();
          co_return;
        }
        if (event.kind == window::Input::kReset || event.kind == window::Input::kUnfocused ||
            event.kind == window::Input::kFocused) {
          releaseKeys();
          clearMouse();
          if (event.kind == window::Input::kFocused) {
            focused_ = true;
            retryCapture_ = true;
          } else if (event.kind == window::Input::kUnfocused) {
            focused_ = false;
          }
        } else if (event.kind == window::Input::kCaptureChanged) {
          captured_ = event.captured;
          clearMouse();
        } else if (event.kind == window::Input::kRelativeMotion && captured_) {
          // Bound a sample before Doom multiplies it by sensitivity and turn speed.
          // Adjacent motion shares a sample; button transitions keep their own place.
          if (mouse_.empty() || mouse_.back().buttons != mouseButtons_) {
            mouse_.push_back({mouseButtons_});
          }
          mouse_.back().dx = static_cast<int>(
              std::clamp<int64_t>(int64_t{mouse_.back().dx} + event.dx, -32767, 32767));
          mouse_.back().dy = static_cast<int>(
              std::clamp<int64_t>(int64_t{mouse_.back().dy} + event.dy, -32767, 32767));
        } else if (event.kind == window::Input::kButton) {
          if (!captured_) {
            if (event.button == 1 && event.buttonAction == 1) {
              retryCapture_ = true;
            }
          } else if (event.button >= 1 && event.button <= 3) {
            // Driver: left/right/middle. Doom: left/right/middle bits 0/1/2.
            auto bit = 1 << (event.button - 1);
            if (event.buttonAction == 1) {
              mouseButtons_ |= bit;
            } else {
              mouseButtons_ &= ~bit;
            }
            if (mouse_.size() >= 64) {
              clearMouse();
            } else {
              mouse_.push_back({mouseButtons_});
            }
          }
        } else if (event.kind == window::Input::kKey && event.key < physical_.size() &&
                   event.keyAction != static_cast<uint8_t>(KeyAction::REPEAT)) {
          const auto key = translate(static_cast<Key>(event.key));
          const bool pressed = event.keyAction == static_cast<uint8_t>(KeyAction::PRESS);
          if (!key || physical_[event.key] == pressed) {
            continue;
          }
          physical_[event.key] = pressed;
          // Both physical Shift/Control/Alt keys map to one Doom key. Releasing one must not
          // release its partner, and duplicate presses must not unbalance Doom's Shift count.
          const auto previous = held_[key];
          held_[key] += pressed ? 1 : -1;
          if ((previous == 0) != (held_[key] == 0)) {
            if (keys_.size() == 512) {
              releaseKeys();
            } else {
              keys_.push_back({key, pressed});
            }
          }
        }
      }
    }
  }

  base::Task configure() {
    while (!quitting_) {
      if (!co_await window_.reconfigured()) {
        if (!quitting_) {
          fail("configuration disconnected.");
        }
        co_return;
      }
    }
  }

  base::Task present() {
    while (!quitting_) {
      auto frame = co_await window_.acquire();
      if (quitting_) {
        break;
      }
      if (!frame.valid()) {
        fail("could not acquire a frame.");
        break;
      }
      const auto surface = frame.surface();
      {
        const drawing::Raster target{surface.pixels, surface.width, surface.height, surface.stride};
        const drawing::Raster source{DG_ScreenBuffer, DOOMGENERIC_RESX, DOOMGENERIC_RESY,
                                     DOOMGENERIC_RESX * 4};
        auto raster = drawing::wrapRaster(target);
        auto image = drawing::borrowRaster(source);
        if (!raster || !image) {
          fail("could not create raster drawing resources.");
          break;
        }
        float width = surface.width;
        float height = width * 3 / 4;
        if (height > surface.height) {
          height = surface.height;
          width = height * 4 / 3;
        }
        auto *canvas = raster->getCanvas();
        canvas->clear(SK_ColorBLACK);
        // Doom's 320x200 image represents a 4:3 screen. Keep its pixels sharp while correcting
        // their aspect, and initialize the letterbox too. These borrowed wrappers die before
        // the lease is submitted or Doom changes its screen buffer.
        canvas->drawImageRect(image,
                              SkRect::MakeXYWH((surface.width - width) / 2,
                                               (surface.height - height) / 2, width, height),
                              SkSamplingOptions(SkFilterMode::kNearest));
      }
      const window::Rectangle damage{0, 0, surface.width, surface.height};
      auto outcome = co_await window_.commit(std::move(frame), &damage, 1);
      if (quitting_) {
        break;
      }
      if (outcome == window::CommitResult::kReconfigured) {
        continue;
      }
      if (outcome != window::CommitResult::kPresented) {
        fail("could not present a frame.");
        break;
      }
      ++frames_;
      if (frameLimit_ && frames_ >= frameLimit_) {
        quitting_ = true;
      }
      break;
    }
    complete();
  }

  base::Task wait(uint32_t ms) {
    timer_ = base::Timer::create();
    timer_.set(kSystemCallTimerRelative, uint64_t(ms ? ms : 1) * 1000);
    auto status = co_await base::Awaitable(executor_, timer_.handle());
    timer_.close();
    if (!quitting_ && status != SystemCallError::kSuccess) {
      fail("timer wait failed.");
    }
    complete();
  }

  base::Executor executor_;
  Sound sound_{executor_};
  bool soundOpened_ = false;
  window::Window window_{executor_};
  base::Timer timer_;
  std::deque<KeyEvent> keys_;
  std::deque<MouseEvent> mouse_;
  int mouseButtons_ = 0;
  int deliveredButtons_ = 0;
  bool focused_ = false;
  bool captured_ = false;
  bool mouseWanted_ = false;
  bool retryCapture_ = false;
  std::array<bool, 256> physical_{};
  std::array<unsigned, 256> held_{};
  std::array<bool, 256> delivered_{};
  uint32_t frameLimit_ = 0;
  uint32_t frames_ = 0;
  uint64_t started_ = 0;
  bool completed_ = false;
  bool quitting_ = false;
  int result_ = 0;
};

static Application *application = nullptr;
static void cleanup() { application->close(); }

int run(int argc, char **argv) {
  uint32_t frameLimit = 0;
  std::vector<char *> arguments{argv[0]};
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--help") == 0) {
      std::puts("Usage: Doom [--frames=N] [-iwad path] [Doom options]\n"
                "WAD search: current directory, DOOMWADDIR, $HOME/Doom (default /Home/Doom).\n"
                "Arrows move/turn; Ctrl fires; Space uses; Shift runs; Alt strafes;\n"
                "comma/period strafe sideways; Escape opens the menu; Tab opens the map.\n"
                "Mouse: move to turn, left fires, right strafes, middle moves forward.\n"
                "Super+Escape releases mouse capture; click the game to capture again.\n"
                "Configuration and saves: $HOME/Doom. PCM sound effects require an audio device.\n"
                "-nosound/-nosfx disable effects. Music is unavailable.");
      return 0;
    }
    if (std::strncmp(argv[i], "--frames=", 9) == 0) {
      char *end = nullptr;
      const auto value = std::strtoul(argv[i] + 9, &end, 10);
      if (!value || value > 1000000 || *end) {
        base::logError("Doom: --frames must be between 1 and 1000000.");
        return 1;
      }
      frameLimit = static_cast<uint32_t>(value);
    } else {
      if (std::strcmp(argv[i], "-gfxmode") == 0 &&
          (i + 1 == argc || std::strcmp(argv[i + 1], "rgba8888") != 0)) {
        base::logError("Doom: the native window requires -gfxmode rgba8888.");
        return 1;
      }
      arguments.push_back(argv[i]);
    }
  }
  arguments.push_back(nullptr);
  Application app(frameLimit);
  application = &app;
  std::atexit(cleanup);
  // Use Doom's conventional key codes, which its config reader/writer maps to DOS scan codes.
  // DoomGeneric's special fire/use/strafe aliases are absent from that table and aren't text.
  key_fire = KEY_RCTRL;
  key_use = ' ';
  key_strafeleft = ',';
  key_straferight = '.';
  doomgeneric_Create(static_cast<int>(arguments.size() - 1), arguments.data());
  while (!app.quitting()) {
    doomgeneric_Tick();
  }
  // This runs the engine's exit callbacks, including configuration persistence. The generated
  // platform overlay exits afterwards, and cleanup stops/drains/closes the native window.
  I_Quit();
  std::exit(app.result());
}
} // namespace desktop::doom

extern "C" void DG_Init() { desktop::doom::application->init(); }
extern "C" int DG_OpenSound(int prefix) {
  return desktop::doom::application->openSound(prefix != 0);
}
extern "C" void DG_CloseSound() { desktop::doom::application->closeSound(); }
extern "C" void DG_DrawFrame() { desktop::doom::application->draw(); }
extern "C" void DG_SleepMs(uint32_t ms) { desktop::doom::application->sleep(ms); }
extern "C" uint32_t DG_GetTicksMs() { return desktop::doom::application->ticks(); }
extern "C" int DG_GetKey(int *pressed, unsigned char *key) {
  return desktop::doom::application->key(pressed, key);
}
extern "C" void DG_SetMouseCapture(int enabled) { desktop::doom::application->capture(enabled); }
extern "C" int DG_GetMouse(int *buttons, int *dx, int *dy) {
  return desktop::doom::application->mouse(buttons, dx, dy);
}
// The current window API sets its caption at creation; Doom uses the fixed native title.
extern "C" void DG_SetWindowTitle(const char *) {}
extern "C" void DG_ReportError(const char *message) {
  desktop::base::logError("Doom: %s", message);
}

int main(int argc, char **argv, char **) { return desktop::doom::run(argc, argv); }
