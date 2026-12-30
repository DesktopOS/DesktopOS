/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Lock
 *   Desktop Core Program
 **********************************************************/
#include "slots.h"
#include "tpm.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <keyboard.capnp.h>
#include <locale/locale.h>
#include <lock.capnp.h>
#include <lock.rpc.h>
#include <memory>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <optional>
#include <power.capnp.h>
#include <power.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <sys/stat.h>
#include <ui/appearance.h>
#include <ui/files/browser.h>
#include <ui/fonts.h>
#include <ui/host.h>
#include <ui/launcher/rows.h>
#include <ui/paint.h>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <window.capnp.h>
#include <window.rpc.h>

// The Lock service: the lock screen, which takes the person's password, and setting that password
// on the trusted path. The compositor keeps the session locked (Compositor.lock); this asks for the
// password and unlocks it. The password is kept as the slots of the user volume's key area, which
// wrap the person's key, sealed to the machine's TPM where it has one. At boot, the lock screen is
// also where the person chooses among several user volumes. See services/lock.md.
namespace desktop::lock {
namespace {

// How often idle time is checked: a minute's lock comes up to this late.
constexpr uint64_t kIdlePoll = 15'000'000;

// system.lock.idle when the settings cannot be read, which is the schema's default, in minutes.
constexpr double kFallbackIdle = 240;

// How long to wait before taking another password after each wrong one, doubling up to the most.
constexpr uint64_t kFirstBackoff = 1'000'000;
constexpr uint64_t kMostBackoff = 30'000'000;

// How long a password sealed to the TPM waits for its driver, which binds once the system volume is
// mounted, shortly after LockScreen starts.
constexpr auto kTpmWait = std::chrono::seconds(10);

// How few wrong passwords the TPM has left to take before its lockout for the lock screen to say
// so.
constexpr uint32_t kFewTries = 3;

// A part of a window's column: its height before the text grows, and the lines of text or controls
// in it, each of which grows with it.
struct Part {
  uint32_t height;
  uint32_t lines = 1;
  constexpr Part operator*(uint32_t count) const { return {height * count, lines * count}; }
};

// How a window's column is spaced: the clear space inside its edges and between its parts.
struct Spacing {
  uint32_t padding;
  uint32_t gap;
};

// The password sheet's width and the room its parts take, in logical units, as Policy's sheets: a
// captioned field is its caption, a gap and its box (library/ui/README.md).
constexpr uint32_t kSheetWidth = 360;
constexpr Spacing kSheet{16, 4};
constexpr Part kLine{18};
constexpr Part kHeading{18};
constexpr Part kButtons{22};
constexpr Part kField{18 + kSheet.gap + 22, 2};

// The lock screen's: as wide as a launcher while it lists volumes, and a sheet otherwise.
constexpr uint32_t kVolumesWidth = 520;
constexpr uint32_t kScreenWidth = 360;
constexpr Spacing kScreen{12, 6};
constexpr Part kEntry{22};
constexpr Part kSeparator{static_cast<uint32_t>(ui::launcher::kSeparatorHeight), 0};
constexpr Part kVolume{static_cast<uint32_t>(ui::launcher::kNotedRowHeight), 2};

// How many volumes the lock screen shows at once; the list scrolls past it.
constexpr size_t kMostVolumes = 6;

// The height of a window whose column stacks `parts`, with each of their lines `growth` taller.
uint32_t stacked(float growth, Spacing spacing, std::initializer_list<Part> parts) {
  uint32_t height = 2 * spacing.padding;
  for (auto part : parts) {
    height += part.height + part.lines * static_cast<uint32_t>(growth);
  }
  return height + spacing.gap * static_cast<uint32_t>(parts.size() > 1 ? parts.size() - 1 : 0);
}

constexpr std::string_view kPowerScope = "power";
constexpr std::string_view kKeysScope = "keys";

uint64_t clockNow(Clock clock) {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(clock, &nanoseconds);
  return nanoseconds / 1000;
}

// What every window draws with, opened at the first.
struct Look {
  ui::AppearanceSettings appearance;
  ui::Fonts fonts;
  ui::Pictures pictures = ui::Pictures::installed();
  bool opened = false;

  bool open() {
    if (!opened) {
      opened = fonts.open(appearance.current());
    }
    return opened;
  }

  // How much each line grows with the text (Fonts::growth).
  float growth() { return open() ? fonts.growth() : 0; }
};

// The edge the password sheet draws, having no frame, as Policy's sheets do.
void drawEdge(SkCanvas &canvas, const ui::Colors &colors) {
  auto width = static_cast<float>(canvas.imageInfo().width());
  auto height = static_cast<float>(canvas.imageInfo().height());
  SkPaint paint;
  paint.setStyle(SkPaint::kStroke_Style);
  paint.setStrokeWidth(1);
  paint.setColor(0xff000000 | colors.darkShadow);
  canvas.drawRect(SkRect::MakeLTRB(0.5f, 0.5f, width - 0.5f, height - 0.5f), paint);
  paint.setColor(0xff000000 | colors.highlight);
  canvas.drawRect(SkRect::MakeLTRB(1.5f, 1.5f, width - 1.5f, height - 1.5f), paint);
}

// A volume the person may start the session with, as Vfs.userVolumes lists it.
struct Volume {
  std::string target;
  std::string label;

  // What tells it from another with the same label: its disk, its size and whether it is encrypted.
  std::string note;
  bool locked = false;
  bool suggested = false;

  // The person's record on it, its key area, empty if it has none.
  std::vector<uint8_t> record;

  // Whether a password starts it: one it is locked under, or for a volume in the clear, the one the
  // key store on it is encrypted under.
  bool asks() const { return locked || hasPassword(record); }
};

// What a volume's row says below its label.
std::string describe(const ::UserVolume::Reader &volume) {
  std::string note = volume.getModel().cStr();
  std::string medium = volume.getMedium().cStr();
  auto add = [&note](const std::string &part) {
    if (!part.empty()) {
      note += (note.empty() ? "" : ", ") + part;
    }
  };
  if (note.empty() && ((medium == "USB") || (medium == "Virtual"))) {
    add(medium + " disk");
  } else if (note.empty() || (medium == "USB")) {
    add(medium);
  }
  add(ui::files::formatSize(volume.getSize(), locale::Locale::system()));
  if (volume.getLocked()) {
    add("encrypted");
  }
  if (volume.getBooted() && (medium != "RAM disk")) {
    add("system disk");
  }
  return note;
}

// A window of one of the forms below: shown, answered through `submit`, and closed with finish().
class Form {
public:
  // `colors` is what it is drawn in, the owner's, and `edged` rules an edge around it.
  Form(base::Executor &executor, Look &look, std::function<ui::Element()> view,
       const ui::Colors &colors, uint32_t padding, bool edged)
      : look_(look), waiters_(executor), host(executor, std::move(view), look.fonts, look.pictures,
                                              colors, options(padding, edged)) {}
  virtual ~Form() = default;
  Form(const Form &) = delete;
  Form &operator=(const Form &) = delete;

  // Its size, for what it shows now.
  virtual uint32_t width() const = 0;
  virtual uint32_t height() const = 0;

  // Opens the window as `role` and focuses `focus`. False if it could not be shown.
  base::Async<bool> show(const char *title, window::Role role, const char *focus) {
    if (!look_.open() || !co_await host.window().open(title, role)) {
      co_return false;
    }
    co_await host.window().setSize(width(), height());
    if (!host.start()) {
      co_return false;
    }
    this->focus(focus);
    co_return true;
  }

  // Puts the keyboard in the control `key`, as what it shows now declares it.
  void focus(const char *key) {
    host.invalidate();
    if (const auto *found = host.tree().find(key)) {
      host.tree().focusOn(found->id);
    }
    host.invalidate();
  }

  // Waits until finish().
  base::Async<bool> wait() {
    while (!done_) {
      co_await waiters_;
    }
    co_return true;
  }

  // Stops the window and closes it. Once only, after show() whether or not it succeeded.
  base::Async<bool> close() {
    lifetime.cancel();
    co_await host.drain();
    host.close();
    co_return true;
  }

  // show(), wait() and close().
  base::Async<bool> run(const char *title, window::Role role, const char *focus) {
    auto shown = co_await show(title, role, focus);
    if (shown) {
      co_await wait();
    }
    co_await close();
    co_return shown;
  }

  void finish() {
    done_ = true;
    waiters_.notify();
  }
  bool done() const { return done_; }

  ui::Lifetime lifetime;

protected:
  // How much each line of the window grows with the text.
  float lineGrowth() const { return look_.growth(); }

  // A key pressed or repeating, before the window's controls see it. True if it took it.
  virtual bool pressed(::Key key) = 0;

private:
  ui::WindowHost::Options options(uint32_t padding, bool edged) {
    ui::WindowHost::Options options;
    options.name = "lock";
    options.padding = static_cast<float>(padding);
    // Only the person may answer.
    options.automation = false;
    options.intercept = [this](const window::Event &event) {
      return (event.kind == window::Input::kKey) &&
             (event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE)) &&
             pressed(static_cast<::Key>(event.key));
    };
    if (edged) {
      options.decorate = [this](SkCanvas &canvas, ui::Faces &, const window::Configuration &) {
        drawEdge(canvas, look_.appearance.current().colors);
      };
    }
    options.ended = [this](ui::WindowHost::End) { finish(); };
    return options;
  }

  Look &look_;
  base::Waiters waiters_;
  bool done_ = false;

public:
  // Declared last, so it is destroyed first.
  ui::WindowHost host;
};

class Lock;

// The lock screen's palette, which its window is drawn in for as long as it is shown.
struct ScreenColors {
  ui::Colors screenColors;
};

// The lock screen, in the compositor's lock window, which shows only while the session is locked.
// It is drawn as the desktop's other surfaces are (library/ui/style.md#hud-surfaces).
//
// `booting`, while the boot waits for the user volume, it lists the volumes there are to start the
// session with, and starts it with the one chosen: at once, or with its password, which unlocks one
// that is encrypted. Otherwise it asks for the password of the session's. Either way the recovery
// key may be typed in place of the password.
class LockScreen : private ScreenColors, public Form {
public:
  LockScreen(base::Executor &executor, Look &look, Lock &lock, bool booting);

  bool booting() const { return booting_; }
  uint32_t width() const override { return booting_ ? kVolumesWidth : kScreenWidth; }
  uint32_t height() const override;

  void tell(std::string message) {
    message_ = std::move(message);
    host.invalidate();
  }

  // The volumes there are to choose from changed.
  void volumesChanged();

protected:
  bool pressed(::Key key) override;

private:
  ui::Element view();
  ui::Element volumeList();
  ui::Element entry();

  // The volume chosen, or none without one or while the session is locked.
  const Volume *chosen() const;
  bool asks() const;
  void choose(const std::string &target);
  void forget();
  void attempt();
  bool scroll(float distance);

  // Puts the keyboard where the lock screen is answered: the password, or the button without one.
  void focusEntry() { focus(asks() ? "password" : "unlock"); }

  // Starts at the suggested volume when the one chosen is not there.
  void settle();

  Lock &lock_;
  bool booting_;
  std::string chosen_;
  size_t first_ = 0;
  float scrolled_ = 0;
  bool recovery_ = false;
  ui::State<std::string> typed_{std::string()};
  std::string message_;
};

// Setting or changing the password, or encrypting, decrypting or giving the user volume a new key,
// in the trusted window: the current password, if there is one, and a new one twice where one is
// chosen, then for a first password the recovery key, once.
class PasswordSheet : public Form {
public:
  enum class Answer { kNone, kSubmitted, kCanceled, kDone };
  enum class Purpose { kPassword, kEncrypt, kDecrypt, kRekey, kReset };

  PasswordSheet(base::Executor &executor, Look &look, Purpose purpose, bool current)
      : Form(
            executor, look, [this] { return view(); }, look.appearance.current().colors,
            kSheet.padding, true),
        purpose_(purpose), current_(current), waiters_(executor) {}

  // Whether it asks for a new password: to set, change or reset one, or to encrypt with none set.
  bool choosing() const {
    return (purpose_ == Purpose::kPassword) || (purpose_ == Purpose::kReset) || !current_;
  }

  const char *title() const {
    switch (purpose_) {
    case Purpose::kPassword:
      return current_ ? "Change your password" : "Set a password";
    case Purpose::kEncrypt:
      return "Encrypt your files";
    case Purpose::kDecrypt:
      return "Decrypt your files";
    case Purpose::kRekey:
      return "Give your files a new key";
    case Purpose::kReset:
      return "Set your password again";
    }
    return "";
  }

  // The recovery key's introduction wraps to three lines at this width.
  uint32_t width() const override { return kSheetWidth; }
  uint32_t height() const override {
    auto growth = lineGrowth();
    if (!recovery_.empty()) {
      return stacked(growth, kSheet, {kHeading, kLine * 3, kLine, kButtons});
    }
    if (!choosing()) {
      return stacked(growth, kSheet, {kHeading, kLine, kField, kLine, kButtons});
    }
    return current_
               ? stacked(growth, kSheet, {kHeading, kLine, kField, kField, kField, kLine, kButtons})
               : stacked(growth, kSheet, {kHeading, kLine, kField, kField, kLine, kButtons});
  }

  // The next thing the person did.
  base::Async<Answer> next() {
    while (answer_ == Answer::kNone && !done()) {
      co_await waiters_;
    }
    auto answer = done() && answer_ == Answer::kNone ? Answer::kCanceled : answer_;
    answer_ = Answer::kNone;
    co_return answer;
  }

  std::string current() const { return current_ ? currentTyped_.get() : std::string(); }
  std::string chosen() const { return chosen_.get(); }

  void tell(std::string message) {
    message_ = std::move(message);
    host.invalidate();
  }

  // Shows the recovery key in place of the fields, until Done.
  void showRecovery(std::string recovery) {
    recovery_ = std::move(recovery);
    message_.clear();
    host.invalidate();
  }

  void clear() {
    for (auto *state : {&currentTyped_, &chosen_, &again_}) {
      auto value = state->get();
      std::fill(value.begin(), value.end(), '\0');
      state->set({});
    }
  }

protected:
  bool pressed(::Key key) override {
    if (key != ::Key::ESCAPE) {
      return false;
    }
    answer(Answer::kCanceled);
    return true;
  }

private:
  ui::Element view();
  void answer(Answer answer) {
    answer_ = answer;
    waiters_.notify();
  }

  Purpose purpose_;
  bool current_;
  base::Waiters waiters_;
  Answer answer_ = Answer::kNone;
  ui::State<std::string> currentTyped_{std::string()};
  ui::State<std::string> chosen_{std::string()};
  ui::State<std::string> again_{std::string()};
  std::string message_;
  std::string recovery_;
};

class Lock {
public:
  explicit Lock(base::Executor &executor)
      : executor_(executor), volumesRead_(executor), personKnown_(executor) {}

  // Connects to the compositor and the namespace, and follows the session's lock and idle time.
  base::Task start();

  base::Async<SystemCallError> lockNow();
  base::Async<SystemCallError> setPassword();
  base::Async<SystemCallError> sleeping();
  base::Async<SystemCallError> woke();

  // Encrypts, decrypts or gives the user volume a new key, asking on the trusted path. See
  // services/lock.md#encrypting-the-user-volume.
  base::Async<SystemCallError> convert(::VolumeConversion conversion);

  // The key store's key, once the person's key is known. See services/lock.md#the-key-store.
  base::Async<SystemCallError> storeKey(Secret &into);

  // Unlocks with what was typed at the lock screen, the password or with `recovery` the recovery
  // key, which opens the person's record: at boot, starting the session with the volume mounted at
  // `target`, and otherwise, with `target` empty, the session. With no password set, anything does.
  void attempt(std::string target, std::string typed, bool recovery);

  // The volumes the boot may go on with, while it waits for one.
  const std::vector<Volume> &volumes() const { return volumes_; }

  // Whether the session takes a password.
  bool sessionAsks() const { return hasPassword(record_); }

  // Shuts the machine down, or restarts it, as a button of the lock screen asks.
  void stopMachine(bool restarting);

private:
  // The person's key from `record` and `typed`, the password: Argon2id, then for a slot sealed to
  // the TPM, unsealing the TPM's half, then the slot. `stretched` is the password as stretched, for
  // the check the lock screen keeps. kRefused for a wrong password; anything else but kOpened has
  // `why` say what the person can do, as may kRefused when the TPM's lockout is near.
  base::Async<Opened> openWithPassword(const std::vector<uint8_t> &record, std::string typed,
                                       Secret &wrapping, Stretched &stretched, std::string &why);

  // Whether `typed` is the current password, and the person's key in `wrapping` if so: by the check
  // once a password has opened the record since LockScreen started, needing neither the TPM nor the
  // disk, and otherwise by opening `record`.
  base::Async<Opened> checkCurrent(const std::vector<uint8_t> &record, std::string typed,
                                   Secret &wrapping, std::string &why);

  // A new password slot's pieces: the password stretched with a new salt, and where the machine has
  // a TPM that seals and unseals again, what it sealed and the secret it sealed. Without one the
  // slot is the password's alone.
  struct NewSlot {
    Stretched stretched;
    std::vector<uint8_t> sealed;
    Secret secret;
  };
  base::Async<bool> newSlot(std::string password, NewSlot &into);
  base::Async<bool> seal(const Stretched &stretched, std::vector<uint8_t> &sealed, Secret &secret);

  // Seals the password slot of the record on `target` to the TPM, if it is the password's alone and
  // the machine has one, with the password `stretched` as it was just typed.
  base::Task sealToTpm(std::string target, Stretched stretched);

  // After the recovery key opened the record: a password, chosen on the trusted path, to open it
  // from then on, in place of one forgotten or sealed to a TPM that no longer opens it. Canceling
  // keeps the slot there is.
  base::Task resetPassword();

  // What the lock screen compares a password with, kept from the last that opened or set the
  // record.
  void keepCheck(const Stretched &stretched);
  PasswordCheck check_;

  base::Task followLocked();
  base::Task followIdle();
  base::Task showScreen();
  base::Task tryUnlock(std::string target, std::string typed, bool recovery);
  base::Task tryStop(bool restarting);
  void tell(std::string message);

  // Follows Vfs.userVolumes, and reads it once: what it answers after `seen`.
  base::Task followVolumes();
  base::Async<bool> readVolumes(uint32_t seen);

  // Makes `volume` the user volume, unlocking it with the keys `wrapping` opens in its record if it
  // is locked. False, with `why` for the person, if the boot still waits for one after.
  base::Async<bool> startWith(Volume volume, const Secret &wrapping, std::string &why);

  // Follows a conversion of the user volume until it finishes, asking every ten seconds, and then
  // drops the key area's slots of the generations it left, as it does at once for one finished
  // already. One at a time.
  base::Task followConversion();
  bool following_ = false;

  // The user volume's mount point, /User, or empty without one.
  std::string userTarget() const;

  // The person's record, the user volume's key area, empty if it has none.
  base::Async<std::vector<uint8_t>> readRecord(const std::string &target);
  base::Async<bool> writeRecord(const std::string &target, const std::vector<uint8_t> &area);

  // system.lock.idle in microseconds; zero locks only when asked.
  uint64_t idleLimit();

  base::Executor &executor_;
  Look look_;
  std::unique_ptr<base::rpc::Client> compositorTransport_;
  std::unique_ptr<rpc::Compositor::Client> compositor_;
  std::unique_ptr<base::rpc::Client> vfsTransport_;
  std::unique_ptr<rpc::Vfs::Client> vfs_;

  // The session as the compositor last said, and the lock screen while it is shown.
  bool locked_ = false;
  std::unique_ptr<LockScreen> screen_;
  bool showing_ = false;

  // The session's record as the lock screen read it.
  std::vector<uint8_t> record_;
  bool attempting_ = false;
  bool stopping_ = false;

  // Vfs.userVolumes as it last answered: whether the boot waits for the user volume, the volumes it
  // may go on with, and the generation, zero before the first answer. Notified as it is read.
  bool waiting_ = false;
  std::vector<Volume> volumes_;
  uint32_t volumesSeen_ = 0;
  bool volumesKnown_ = false;
  base::Waiters volumesRead_;

  // Wrong passwords since the last right one, and when the next is taken.
  unsigned wrong_ = 0;
  uint64_t retryAt_ = 0;

  // Covered for sleep, which the lock screen does not show over, and whether it was locked before.
  bool coveredForSleep_ = false;
  bool lockedBeforeSleep_ = false;

  // The last input, by the wall clock, as idle time last said, and that idle time.
  uint64_t lastInput_ = 0;
  uint64_t lastIdle_ = 0;
  bool justWoke_ = false;

  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> settingsWatcher_;
  bool settingsOpened_ = false;

  // Setting the password, and converting the user volume, are one at a time.
  bool settingPassword_ = false;

  // The person's key, once a password or recovery key typed here has opened the record, or a first
  // password made it, and storeKey's callers waiting for it, for start() to reach the namespace,
  // and for the boot to have its user volume.
  void remember(const Secret &wrapping);
  Secret person_;
  base::Waiters personKnown_;
};

LockScreen::LockScreen(base::Executor &executor, Look &look, Lock &lock, bool booting)
    : ScreenColors{ui::hudColors(look.appearance.current().colors, ui::HudSurface::Popup)},
      Form(
          executor, look, [this] { return view(); }, screenColors, kScreen.padding, false),
      lock_(lock), booting_(booting) {
  settle();
}

uint32_t LockScreen::height() const {
  auto growth = lineGrowth();
  if (!booting_) {
    return asks() ? stacked(growth, kScreen, {kHeading, kEntry, kLine, kSeparator, kButtons})
                  : stacked(growth, kScreen, {kHeading, kEntry, kSeparator, kButtons});
  }
  auto rows = std::clamp<size_t>(lock_.volumes().size(), 1, kMostVolumes);
  return stacked(
      growth, kScreen,
      {kHeading, kVolume * static_cast<uint32_t>(rows), kEntry, kLine, kSeparator, kButtons});
}

const Volume *LockScreen::chosen() const {
  for (const auto &volume : lock_.volumes()) {
    if (booting_ && (volume.target == chosen_)) {
      return &volume;
    }
  }
  return nullptr;
}

bool LockScreen::asks() const {
  const auto *volume = chosen();
  return booting_ ? (volume && volume->asks()) : lock_.sessionAsks();
}

void LockScreen::settle() {
  if (!booting_ || chosen()) {
    return;
  }
  forget();
  chosen_.clear();
  for (const auto &volume : lock_.volumes()) {
    if (chosen_.empty() || volume.suggested) {
      chosen_ = volume.target;
    }
  }
}

void LockScreen::volumesChanged() {
  auto before = chosen_;
  settle();
  if (chosen_ != before) {
    focusEntry();
  }
  host.perform([this] { return host.window().setSize(width(), height()); });
  host.invalidate();
}

void LockScreen::forget() {
  auto typed = typed_.get();
  std::fill(typed.begin(), typed.end(), '\0');
  typed_.set({});
  recovery_ = false;
  message_.clear();
}

void LockScreen::choose(const std::string &target) {
  if (target != chosen_) {
    forget();
    chosen_ = target;
  }
  focusEntry();
}

bool LockScreen::pressed(::Key key) {
  if (key == ::Key::ESCAPE) {
    return true;
  }
  const auto &volumes = lock_.volumes();
  if (!booting_ || volumes.empty() || ((key != ::Key::UP) && (key != ::Key::DOWN))) {
    return false;
  }
  size_t at = 0;
  while ((at + 1 < volumes.size()) && (volumes[at].target != chosen_)) {
    ++at;
  }
  if (key == ::Key::DOWN) {
    at = std::min(at + 1, volumes.size() - 1);
  } else if (at > 0) {
    --at;
  }
  if (at < first_) {
    first_ = at;
  } else if (at >= first_ + kMostVolumes) {
    first_ = at + 1 - kMostVolumes;
  }
  choose(volumes[at].target);
  return true;
}

// The wheel moves the list by whole rows, keeping what is left of one for the next turn.
bool LockScreen::scroll(float distance) {
  auto count = lock_.volumes().size();
  if (count <= kMostVolumes) {
    return false;
  }
  auto height = ui::launcher::kNotedRowHeight + 2 * lineGrowth();
  scrolled_ += distance;
  auto rows = std::trunc(scrolled_ / height);
  scrolled_ -= rows * height;
  auto first =
      std::clamp(static_cast<float>(first_) + rows, 0.0f, static_cast<float>(count - kMostVolumes));
  auto moved = static_cast<size_t>(first) != first_;
  first_ = static_cast<size_t>(first);
  return moved;
}

ui::Element LockScreen::volumeList() {
  const auto &volumes = lock_.volumes();
  auto height = ui::launcher::kNotedRowHeight + 2 * lineGrowth();
  first_ = std::min(first_, volumes.size() - std::min(volumes.size(), kMostVolumes));
  auto wheel = [this](float distance) { return scroll(distance); };
  std::vector<ui::Element> rows;
  for (auto index = first_; index < std::min(volumes.size(), first_ + kMostVolumes); ++index) {
    const auto &volume = volumes[index];
    ui::launcher::Look look;
    look.name = volume.label.empty() ? volume.target : volume.label;
    look.note = volume.note;
    look.picture = ui::launcher::Picture::kDisk;
    look.selected = volume.target == chosen_;

    // Starts the session with it at once, or asks for its password.
    rows.push_back(ui::launcher::row("volume-" + std::to_string(index), std::move(look),
                                     {lifetime.token(),
                                      [this, target = volume.target] {
                                        choose(target);
                                        if (!asks()) {
                                          attempt();
                                        }
                                      }},
                                     height));
  }
  if (rows.empty()) {
    auto none = ui::label("none", "No user volume is attached.", ui::LabelStyle::Secondary);
    none.height = height;
    rows.push_back(std::move(none));
  }
  auto shown = static_cast<float>(rows.size()) * height;
  std::vector<ui::Element> across;
  across.push_back(ui::launcher::list("rows", std::move(rows), shown, 0, wheel));
  if (volumes.size() > kMostVolumes) {
    across.push_back(ui::launcher::scrollBar(
        "scroll",
        {static_cast<float>(volumes.size()) * height, static_cast<float>(kMostVolumes) * height,
         static_cast<float>(first_) * height},
        [this, height](float offset) {
          first_ = static_cast<size_t>(std::lround(offset / height));
          host.invalidate();
        },
        wheel));
  }
  return ui::row("volumes", std::move(across));
}

// The password and the button that answers it, or the button alone where there is none to type,
// which leaves its place to the message while the session is locked.
ui::Element LockScreen::entry() {
  std::vector<ui::Element> across;
  if (asks()) {
    auto field = ui::field("password", recovery_ ? "Recovery key" : "Password", typed_.bind(),
                           {.compact = true, .secret = !recovery_});
    field.width = ui::fill();
    across.push_back(std::move(field));
  } else {
    auto message =
        ui::label("message", booting_ ? std::string() : message_, ui::LabelStyle::Secondary);
    message.width = ui::fill();
    across.push_back(std::move(message));
  }
  across.push_back(ui::defaultButton("unlock", (booting_ && !asks()) ? "Start" : "Unlock",
                                     {lifetime.token(), [this] { attempt(); }},
                                     !booting_ || chosen()));
  return ui::row("entry", std::move(across), {.gap = static_cast<float>(kScreen.gap)});
}

ui::Element LockScreen::view() {
  std::vector<ui::Element> rows;
  rows.push_back(
      ui::label("title", (booting_ && (lock_.volumes().size() > 1)) ? "Choose a Volume" : "Locked",
                ui::LabelStyle::Heading));
  if (booting_) {
    rows.push_back(volumeList());
  }
  rows.push_back(entry());
  if (booting_ || asks()) {
    rows.push_back(ui::label("message", message_, ui::LabelStyle::Secondary));
  }
  rows.push_back(ui::launcher::separator("rule"));

  std::vector<ui::Element> below;
  if (asks()) {
    below.push_back(ui::button("recovery", recovery_ ? "Use the Password" : "Use the Recovery Key",
                               {lifetime.token(), [this] {
                                  auto recovery = !recovery_;
                                  forget();
                                  recovery_ = recovery;
                                  focusEntry();
                                }}));
  }
  below.push_back(ui::spacer("gap"));
  below.push_back(ui::icon("restart", ui::Icon::Restart, "Restart",
                           {lifetime.token(), [this] { lock_.stopMachine(true); }}));
  below.push_back(ui::icon("shutdown", ui::Icon::Power, "Shut Down",
                           {lifetime.token(), [this] { lock_.stopMachine(false); }}));
  rows.push_back(ui::row("below", std::move(below)));
  return ui::column("screen", std::move(rows), {.gap = static_cast<float>(kScreen.gap)});
}

void LockScreen::attempt() {
  if (booting_ && !chosen()) {
    return;
  }
  auto typed = typed_.get();
  auto recovery = recovery_;
  forget();
  recovery_ = recovery;
  host.invalidate();
  lock_.attempt(booting_ ? chosen_ : std::string(), std::move(typed), recovery);
}

ui::Element PasswordSheet::view() {
  std::vector<ui::Element> rows;
  if (!recovery_.empty()) {
    rows.push_back(ui::label("title", "Your recovery key", ui::LabelStyle::Heading));
    rows.push_back(ui::paragraph("introduction",
                                 "Write this down and keep it away from this computer. It unlocks "
                                 "your files if you lose the password, and is not shown again:"));
    rows.push_back(ui::label("recovery", recovery_));
    rows.push_back(ui::row(
        "answer", {ui::spacer("gap"), ui::defaultButton("done", "Done", {lifetime.token(), [this] {
                                                                           answer(Answer::kDone);
                                                                         }})}));
    return ui::column("sheet", std::move(rows));
  }

  const char *introduction = "";
  const char *action = "";
  switch (purpose_) {
  case Purpose::kPassword:
    introduction = "It unlocks the session and your files.";
    action = current_ ? "Change" : "Set";
    break;
  case Purpose::kEncrypt:
    introduction = current_ ? "Your files stay usable while they are encrypted."
                            : "It unlocks the session and your files.";
    action = "Encrypt";
    break;
  case Purpose::kDecrypt:
    introduction = "Anyone with the disk will be able to read them.";
    action = "Decrypt";
    break;
  case Purpose::kRekey:
    introduction = "Use this if your password or recovery key may have leaked.";
    action = "New Key";
    break;
  case Purpose::kReset:
    introduction = "It unlocks the session and your files from now on.";
    action = "Set";
    break;
  }
  rows.push_back(ui::label("title", title(), ui::LabelStyle::Heading));
  rows.push_back(ui::label("introduction", introduction));
  if (current_) {
    rows.push_back(ui::field("current",
                             (purpose_ == Purpose::kPassword) ? "Current password" : "Password",
                             currentTyped_.bind(), {.secret = true}));
  }
  if (choosing()) {
    rows.push_back(ui::field("chosen", "New password", chosen_.bind(), {.secret = true}));
    rows.push_back(ui::field("again", "New password again", again_.bind(), {.secret = true}));
  }
  rows.push_back(ui::label("message", message_, ui::LabelStyle::Secondary));
  rows.push_back(ui::row(
      "answer",
      {ui::spacer("gap"),
       ui::button("cancel", "Cancel", {lifetime.token(), [this] { answer(Answer::kCanceled); }}),
       ui::defaultButton("change", action, {lifetime.token(), [this] {
                                              if (choosing() && chosen_.get().empty()) {
                                                tell("Type the new password.");
                                              } else if (choosing() &&
                                                         (chosen_.get() != again_.get())) {
                                                tell("The new passwords do not match.");
                                              } else {
                                                answer(Answer::kSubmitted);
                                              }
                                            }})}));
  return ui::column("sheet", std::move(rows));
}

base::Task Lock::start() {
  for (auto [name, transport, interface] :
       {std::tuple{"windows", &compositorTransport_, rpc::Compositor::kInterfaceId},
        std::tuple{"vfs", &vfsTransport_, rpc::Vfs::kInterfaceId}}) {
    auto opened = co_await base::openService(executor_, name);
    if (!opened.ok()) {
      base::logWarning("Could not reach %s (%ld); the session cannot be locked.", name,
                       static_cast<long>(opened.status()));
      co_return;
    }
    *transport =
        std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(), interface);
    (*transport)->start();
  }
  compositor_ = std::make_unique<rpc::Compositor::Client>(*compositorTransport_);
  vfs_ = std::make_unique<rpc::Vfs::Client>(*vfsTransport_);
  personKnown_.notify();

  lastInput_ = clockNow(Clock::kRealtime);
  executor_.spawn(followLocked());
  executor_.spawn(followIdle());

  // At boot the session waits for the person while there are several user volumes to choose from or
  // the one there is is encrypted. One in the clear with a password set lets the session start,
  // covered, until it is typed: the person's key it opens is what the key store is encrypted under.
  (void)co_await readVolumes(0);
  if (waiting_) {
    base::logInfo("%s before the session starts.",
                  (volumes_.size() > 1) ? "Asking for the user volume" : "Asking for the password");
    (void)co_await lockNow();
  } else if (hasPassword(co_await readRecord(userTarget()))) {
    base::logInfo("Asking for the password before the session starts.");
    (void)co_await lockNow();
  }
  executor_.spawn(followVolumes());
}

base::Task Lock::followVolumes() {
  while (co_await readVolumes(volumesSeen_)) {
  }
}

base::Async<bool> Lock::readVolumes(uint32_t seen) {
  auto request = vfs_->userVolumesRequest();
  request.setSeen(seen);
  auto answered = co_await request.send();
  auto waiting = false;
  uint32_t generation = volumesSeen_;
  std::vector<Volume> volumes;
  if (answered.ok()) {
    auto results = answered.results();
    waiting = results.getWaiting();
    generation = results.getGeneration();
    for (auto listed : results.getVolumes()) {
      Volume volume{listed.getTarget().cStr(), listed.getLabel().cStr(), describe(listed),
                    listed.getLocked(),        listed.getSuggested(),    {}};
      volume.record = co_await readRecord(volume.target);
      volumes.push_back(std::move(volume));
    }
  } else {
    base::logError("Asking for the user volumes failed with %ld.",
                   static_cast<long>(answered.status()));
  }

  // Unless a later answer was read while this one's records were.
  if (generation >= volumesSeen_) {
    waiting_ = waiting;
    volumes_ = std::move(volumes);
    volumesSeen_ = generation;
    if (screen_ && screen_->booting() && !attempting_) {
      waiting_ ? screen_->volumesChanged() : screen_->finish();
    }
  }
  volumesKnown_ = true;
  volumesRead_.notify();
  personKnown_.notify();
  co_return answered.ok();
}

base::Task Lock::followLocked() {
  uint32_t seen = 0;
  for (;;) {
    auto request = compositor_->lockedRequest();
    request.setSince(seen);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      base::logError("Following the session's lock failed with %ld.",
                     static_cast<long>(answered.status()));
      co_return;
    }
    seen = answered.results().getGeneration();
    locked_ = answered.results().getLocked();
    if (locked_ && !coveredForSleep_ && !showing_) {
      executor_.spawn(showScreen());
    } else if (!locked_ && screen_) {
      screen_->finish();
    }
  }
}

base::Task Lock::showScreen() {
  showing_ = true;
  while (!volumesKnown_) {
    co_await volumesRead_;
  }
  record_ = co_await readRecord(userTarget());
  screen_ = std::make_unique<LockScreen>(executor_, look_, *this, waiting_);
  auto shown = !locked_ || co_await screen_->run("Locked", window::Role::kLock, "password");
  if (!shown) {
    base::logWarning("The lock screen could not be shown; the session stays covered until it is "
                     "locked again.");
  }
  screen_.reset();
  record_.clear();
  showing_ = false;

  // Locked again while the last screen closed, or the boot no longer waits for what it showed.
  if (shown && locked_ && !coveredForSleep_) {
    executor_.spawn(showScreen());
  }
}

void Lock::tell(std::string message) {
  if (screen_) {
    screen_->tell(std::move(message));
  }
}

void Lock::stopMachine(bool restarting) {
  if (!std::exchange(stopping_, true)) {
    executor_.spawn(tryStop(restarting));
  }
}

base::Task Lock::tryStop(bool restarting) {
  tell(restarting ? "Restarting..." : "Shutting down...");
  auto opened = co_await base::openService(executor_, "power");
  auto status = opened.status();
  if (opened.ok()) {
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Power::kInterfaceId);
    rpc::Power::Client power(transport);
    transport.start();

    // Answered only if the machine does not stop.
    constexpr const char *kReason = "requested from the lock screen";
    if (restarting) {
      auto request = power.restartRequest();
      request.setReason(kReason);
      status = (co_await request.send()).status();
    } else {
      auto request = power.shutdownRequest();
      request.setReason(kReason);
      status = (co_await request.send()).status();
    }
    transport.close();
  }
  base::logError("%s failed (%ld).", restarting ? "Restart" : "Shutdown",
                 static_cast<long>(status));
  stopping_ = false;
  tell(restarting ? "Could not restart." : "Could not shut down.");
}

void Lock::attempt(std::string target, std::string typed, bool recovery) {
  if (attempting_) {
    return;
  }
  attempting_ = true;
  executor_.spawn(tryUnlock(std::move(target), std::move(typed), recovery));
}

base::Task Lock::tryUnlock(std::string target, std::string typed, bool recovery) {
  // A copy, since the volumes may change meanwhile.
  std::optional<Volume> volume;
  for (const auto &offered : volumes_) {
    if (!target.empty() && (offered.target == target)) {
      volume = offered;
    }
  }
  auto record = volume ? volume->record : record_;
  auto asks = volume ? volume->asks() : hasPassword(record);
  auto now = clockNow(Clock::kMonotonic);
  Secret wrapping;
  Stretched stretched;
  std::string why;
  auto opened = Opened::kOpened;
  if (!target.empty() && !volume) {
    opened = Opened::kFailed;
    why = "That volume is gone.";
  } else if (asks && (now < retryAt_)) {
    opened = Opened::kFailed;
    why = "Wait " + std::to_string((retryAt_ - now + 999'999) / 1'000'000) +
          " s before trying again.";
  } else if (asks) {
    if (recovery) {
      opened = openRecovery(record, typed, wrapping);
    } else if (volume) {
      opened = co_await openWithPassword(record, typed, wrapping, stretched, why);
    } else {
      opened = co_await checkCurrent(record, typed, wrapping, why);
    }
    if (opened == Opened::kRefused) {
      auto backoff = std::min(kMostBackoff, kFirstBackoff << std::min(wrong_, 5u));
      ++wrong_;
      retryAt_ = clockNow(Clock::kMonotonic) + backoff;
      if (why.empty()) {
        why = recovery ? "Wrong recovery key." : "Wrong password.";
      }
    } else if (opened != Opened::kOpened) {
      base::logError("The person's record could not be opened (%d); the session stays locked.",
                     static_cast<int>(opened));
      if (why.empty()) {
        why = "The password could not be checked.";
      }
    } else {
      wrong_ = 0;
    }
  }
  std::fill(typed.begin(), typed.end(), '\0');

  // At boot, the user volume, then the session.
  auto unlocked =
      (opened == Opened::kOpened) && (!volume || co_await startWith(*volume, wrapping, why));
  if (unlocked) {
    if (asks) {
      remember(wrapping);
      if (stretched.key.size()) {
        keepCheck(stretched);
      }
    }
    auto answered = co_await compositor_->unlockRequest().send();
    if (!answered.ok()) {
      base::logError("Unlocking the session failed with %ld.",
                     static_cast<long>(answered.status()));
    }

    // The recovery key stands in for a password forgotten or sealed to a TPM that no longer opens
    // it, so another is asked for; a password the TPM did not seal is sealed now.
    if (recovery) {
      executor_.spawn(resetPassword());
    } else if (stretched.key.size() && !stretched.sealed) {
      executor_.spawn(sealToTpm(userTarget(), std::move(stretched)));
    }
  } else {
    tell(why);
    if (screen_ && screen_->booting()) {
      // Volumes that came or went meanwhile.
      waiting_ ? screen_->volumesChanged() : screen_->finish();
    }
  }
  attempting_ = false;
}

base::Async<bool> Lock::startWith(Volume volume, const Secret &wrapping, std::string &why) {
  // The volume's keys, oldest generation first.
  std::vector<VolumeKey> keys;
  if (volume.locked &&
      ((volumeKeys(volume.record, wrapping, keys) != Opened::kOpened) || keys.empty())) {
    why = "Your files could not be unlocked.";
    co_return false;
  }

  auto choosing = vfs_->chooseUserRequest();
  choosing.setTarget(volume.target.c_str());
  auto status = (co_await choosing.send()).status();
  for (const auto &key : keys) {
    if (status != SystemCallError::kSuccess) {
      break;
    }
    auto request = vfs_->unlockRequest();
    request.setTarget(volume.target.c_str());
    request.setGeneration(key.generation);
    request.setKey(capnp::Data::Reader(key.key.data(), key.key.size()));
    status = (co_await request.send()).status();
  }

  // The boot goes on if the volume was unlocked but cannot be used and there is no other, with no
  // user volume.
  (void)co_await readVolumes(0);
  if ((status != SystemCallError::kSuccess) || waiting_) {
    base::logError("%s could not be made the user volume (%ld).", volume.target.c_str(),
                   static_cast<long>(status));
    why = volume.locked ? "Your files could not be unlocked." : "That volume could not be used.";
    co_return false;
  }
  base::logInfo("The session starts, with %s chosen.", volume.target.c_str());
  if (volume.locked) {
    executor_.spawn(followConversion());
  }
  co_return true;
}

base::Async<Opened> Lock::openWithPassword(const std::vector<uint8_t> &record, std::string typed,
                                           Secret &wrapping, Stretched &stretched,
                                           std::string &why) {
  auto how = stretchPassword(record, typed, stretched);
  std::fill(typed.begin(), typed.end(), '\0');
  if (how != Opened::kOpened) {
    co_return how;
  }

  Secret unsealed;
  if (stretched.sealed) {
    auto tpm = co_await Tpm::open(executor_, kTpmWait);
    if (!tpm) {
      base::logWarning("The password is sealed to a TPM, and this machine has none.");
      why = "This computer has no TPM. Use the recovery key.";
      co_return Opened::kFailed;
    }
    Secret auth;
    auto result = tpmAuth(stretched, auth)
                      ? co_await tpm->unseal(stretched.sealedObject, auth, unsealed)
                      : Unsealed::kFailed;
    Lockout lockout;
    switch (result) {
    case Unsealed::kUnsealed:
      break;
    case Unsealed::kRefused:
      if (co_await tpm->lockout(lockout) && (lockout.most > lockout.failures) &&
          (lockout.most - lockout.failures <= kFewTries)) {
        why = "Wrong password. " + std::to_string(lockout.most - lockout.failures) +
              " more and the TPM locks out.";
      }
      co_return Opened::kRefused;
    case Unsealed::kLockedOut:
      why = (co_await tpm->lockout(lockout) && lockout.interval)
                ? "The TPM is locked out for " + std::to_string((lockout.interval + 59) / 60) +
                      " min. Use the recovery key."
                : std::string("The TPM is locked out. Use the recovery key.");
      base::logWarning("The TPM is in its lockout after %u wrong passwords.", lockout.failures);
      co_return Opened::kFailed;
    case Unsealed::kOtherTpm:
      base::logWarning("The password was sealed by another TPM, or this one before it was "
                       "cleared.");
      why = "Sealed by another TPM. Use the recovery key.";
      co_return Opened::kFailed;
    case Unsealed::kOwnerPassword:
      base::logWarning("The TPM's owner hierarchy has a password, so no storage key can be made.");
      why = "The TPM has an owner password. Use the recovery key.";
      co_return Opened::kFailed;
    case Unsealed::kFailed:
      why = "The TPM did not answer. Use the recovery key.";
      co_return Opened::kFailed;
    }
  }

  how = openStretched(record, stretched, unsealed, wrapping);
  if ((how != Opened::kOpened) && (how != Opened::kRefused)) {
    why = "Your password record could not be read.";
  }
  co_return how;
}

base::Async<Opened> Lock::checkCurrent(const std::vector<uint8_t> &record, std::string typed,
                                       Secret &wrapping, std::string &why) {
  if (check_.value.size() && person_.size()) {
    auto same = checkPassword(check_, typed);
    std::fill(typed.begin(), typed.end(), '\0');
    if (!same) {
      co_return Opened::kRefused;
    }
    wrapping = Secret(person_.size());
    std::copy(person_.data(), person_.data() + person_.size(), wrapping.data());
    co_return Opened::kOpened;
  }
  Stretched stretched;
  auto opened = co_await openWithPassword(record, std::move(typed), wrapping, stretched, why);
  if (opened == Opened::kOpened) {
    keepCheck(stretched);
  }
  co_return opened;
}

void Lock::keepCheck(const Stretched &stretched) {
  if (!makeCheck(stretched, check_)) {
    check_.value.clear();
  }
}

base::Async<bool> Lock::seal(const Stretched &stretched, std::vector<uint8_t> &sealed,
                             Secret &secret) {
  sealed.clear();
  secret.clear();
  auto tpm = co_await Tpm::open(executor_, std::chrono::seconds(0));
  if (!tpm) {
    co_return false;
  }
  Secret auth;
  secret = Secret(kTpmSecretSize);
  auto result = Unsealed::kFailed;
  if (tpmAuth(stretched, auth) &&
      (RAND_bytes(secret.data(), static_cast<int>(secret.size())) == 1)) {
    result = co_await tpm->seal(auth, secret, sealed);

    // Unsealed once before a slot depends on it, since the slot it replaces opened without the TPM.
    if (result == Unsealed::kUnsealed) {
      Secret opened;
      result = co_await tpm->unseal(sealed, auth, opened);
      if ((result == Unsealed::kUnsealed) &&
          ((opened.size() != secret.size()) ||
           CRYPTO_memcmp(opened.data(), secret.data(), secret.size()))) {
        result = Unsealed::kFailed;
      }
    }
  }
  if (result != Unsealed::kUnsealed) {
    base::logWarning(
        "The password could not be sealed to the TPM (%d); it is the password's alone.",
        static_cast<int>(result));
    sealed.clear();
    secret.clear();
    co_return false;
  }
  co_return true;
}

base::Async<bool> Lock::newSlot(std::string password, NewSlot &into) {
  auto stretched = stretchNew(password, {}, into.stretched);
  std::fill(password.begin(), password.end(), '\0');
  if (!stretched) {
    co_return false;
  }
  (void)co_await seal(into.stretched, into.sealed, into.secret);
  into.stretched.sealed = !into.sealed.empty();
  into.stretched.sealedObject = into.sealed;
  co_return true;
}

base::Task Lock::sealToTpm(std::string target, Stretched stretched) {
  std::vector<uint8_t> sealed;
  Secret secret;
  if (target.empty() || settingPassword_ || !person_.size() ||
      !co_await seal(stretched, sealed, secret)) {
    co_return;
  }

  // Unless the password changed meanwhile.
  auto record = co_await readRecord(target);
  std::vector<uint8_t> written;
  if (!passwordSlotIs(record, stretched) ||
      !setStretchedPassword(record, stretched, sealed, secret, person_, written) ||
      !co_await writeRecord(target, written)) {
    co_return;
  }
  stretched.sealed = true;
  stretched.sealedObject = sealed;
  keepCheck(stretched);
  base::logInfo("The person's password is sealed to this machine's TPM.");
}

base::Task Lock::resetPassword() {
  auto target = userTarget();
  if (target.empty() || settingPassword_ || !person_.size()) {
    co_return;
  }
  settingPassword_ = true;
  PasswordSheet sheet(executor_, look_, PasswordSheet::Purpose::kReset, false);
  if (co_await sheet.show(sheet.title(), window::Role::kTrusted, "chosen")) {
    while (co_await sheet.next() == PasswordSheet::Answer::kSubmitted) {
      auto chosen = sheet.chosen();
      sheet.clear();
      NewSlot slot;
      auto record = co_await readRecord(target);
      std::vector<uint8_t> written;
      if (!co_await newSlot(std::move(chosen), slot) ||
          !setStretchedPassword(record, slot.stretched, slot.sealed, slot.secret, person_,
                                written)) {
        sheet.tell("The password could not be set.");
        continue;
      }
      if (!co_await writeRecord(target, written)) {
        sheet.tell("The password could not be saved.");
        continue;
      }
      keepCheck(slot.stretched);
      base::logInfo("The person's password was set again after the recovery key%s.",
                    slot.sealed.empty() ? "" : ", sealed to the TPM");
      break;
    }
  }
  sheet.clear();
  co_await sheet.close();
  settingPassword_ = false;
}

base::Async<SystemCallError> Lock::lockNow() {
  if (!compositor_) {
    co_return SystemCallError::kNotReady;
  }
  auto answered = co_await compositor_->lockRequest().send();
  co_return answered.status();
}

base::Async<SystemCallError> Lock::sleeping() {
  if (!compositor_) {
    co_return SystemCallError::kSuccess;
  }
  lockedBeforeSleep_ = locked_;
  coveredForSleep_ = true;
  if (screen_) {
    screen_->finish();
  }
  auto answered = co_await compositor_->lockRequest().send();
  co_return answered.status();
}

base::Async<SystemCallError> Lock::woke() {
  if (!compositor_ || !std::exchange(coveredForSleep_, false)) {
    co_return SystemCallError::kSuccess;
  }

  // The compositor counts waking as input, which is not the person's.
  justWoke_ = true;
  auto limit = idleLimit();
  auto quiet = clockNow(Clock::kRealtime) - std::min(lastInput_, clockNow(Clock::kRealtime));
  if (lockedBeforeSleep_ || (limit && (quiet >= limit))) {
    base::logInfo("Woke with the session locked.");
    if (!showing_) {
      executor_.spawn(showScreen());
    }
    co_return SystemCallError::kSuccess;
  }
  auto answered = co_await compositor_->unlockRequest().send();
  co_return answered.status();
}

base::Task Lock::followIdle() {
  base::Timer timer;
  try {
    timer = base::Timer::create();
  } catch (const std::exception &thrown) {
    base::logWarning("Could not make the idle timer (%s); the session will not lock when idle.",
                     thrown.what());
    co_return;
  }

  for (;;) {
    timer.setAfter(std::chrono::microseconds(kIdlePoll), std::chrono::microseconds(kIdlePoll / 4));
    if (co_await base::Awaitable(executor_, timer.handle()) != SystemCallError::kSuccess) {
      co_return;
    }

    auto idle = co_await compositor_->idleRequest().send();
    if (!idle.ok()) {
      continue;
    }
    auto microseconds = idle.results().getMicroseconds();
    if ((microseconds < lastIdle_) && !std::exchange(justWoke_, false)) {
      lastInput_ = clockNow(Clock::kRealtime) - microseconds;
    }
    lastIdle_ = microseconds;

    auto limit = idleLimit();
    if (limit && !locked_ && !coveredForSleep_ && (microseconds >= limit)) {
      base::logInfo("Locking the session after %llu minute(s) without input.",
                    static_cast<unsigned long long>(limit / 60'000'000));
      (void)co_await lockNow();
    }
  }
}

uint64_t Lock::idleLimit() {
  if (!settingsOpened_) {
    settingsOpened_ = true;
    settings::Diagnostic error;
    settings_ = settings::domain::open({}, "system.lock", error);
    if (!settings_ || !error.message.empty()) {
      base::logWarning("The lock settings could not be read: %s.", error.format().c_str());
    }
    if (settings_) {
      settingsWatcher_ = std::make_unique<settings::Watcher>(
          executor_, *settings_, settings::Roots{}, "system.lock",
          [](const settings::Diagnostic &error) {
            base::logWarning("The lock settings were not applied: %s.", error.format().c_str());
          });
    }
  }
  auto *minutes = settings_ ? settings_->get("idle") : nullptr;
  auto value = (minutes && minutes->isNumber()) ? minutes->asNumber() : kFallbackIdle;
  return static_cast<uint64_t>(std::llround(std::max(value, 0.0) * 60'000'000.0));
}

std::string Lock::userTarget() const {
  struct stat found = {};
  return stat("/User", &found) ? std::string() : std::string("/User");
}

base::Async<std::vector<uint8_t>> Lock::readRecord(const std::string &target) {
  if (target.empty() || !vfs_) {
    co_return std::vector<uint8_t>();
  }
  auto request = vfs_->keyAreaRequest();
  request.setTarget(target.c_str());
  auto answered = co_await request.send();
  if (!answered.ok()) {
    co_return std::vector<uint8_t>();
  }
  auto area = answered.results().getArea();
  co_return std::vector<uint8_t>(area.begin(), area.end());
}

base::Async<bool> Lock::writeRecord(const std::string &target, const std::vector<uint8_t> &area) {
  auto request = vfs_->setKeyAreaRequest();
  request.setTarget(target.c_str());
  request.setArea(capnp::Data::Reader(area.data(), area.size()));
  auto answered = co_await request.send();
  if (!answered.ok()) {
    base::logError("Writing the person's record to %s failed with %ld.", target.c_str(),
                   static_cast<long>(answered.status()));
  }
  co_return answered.ok();
}

base::Async<SystemCallError> Lock::setPassword() {
  if (!vfs_) {
    co_return SystemCallError::kNotReady;
  }
  auto target = userTarget();
  if (target.empty()) {
    co_return SystemCallError::kNotFound;
  }
  if (settingPassword_) {
    co_return SystemCallError::kBusy;
  }
  settingPassword_ = true;

  auto record = co_await readRecord(target);
  auto had = hasPassword(record);
  PasswordSheet sheet(executor_, look_, PasswordSheet::Purpose::kPassword, had);
  auto status = SystemCallError::kBusy;
  if (co_await sheet.show(sheet.title(), window::Role::kTrusted, had ? "current" : "chosen")) {
    status = SystemCallError::kCanceled;
    for (;;) {
      auto answer = co_await sheet.next();
      if (answer == PasswordSheet::Answer::kCanceled) {
        break;
      }
      if (answer == PasswordSheet::Answer::kDone) {
        status = SystemCallError::kSuccess;
        break;
      }

      // Submitted: the current password opens the record, which is then written with a slot for
      // the new one, sealed to the TPM where there is one; a first password makes the record, with
      // a recovery key to show.
      auto current = sheet.current();
      auto chosen = sheet.chosen();
      sheet.clear();
      std::vector<uint8_t> written;
      std::string recovery;
      Secret wrapping;
      if (had) {
        std::string why;
        auto opened = co_await checkCurrent(record, std::move(current), wrapping, why);
        if (opened != Opened::kOpened) {
          std::fill(chosen.begin(), chosen.end(), '\0');
          sheet.tell((opened == Opened::kRefused) ? "Wrong current password."
                     : why.empty()                ? "Your password record could not be read."
                                                  : why);
          continue;
        }
      }
      NewSlot slot;
      auto made = co_await newSlot(std::move(chosen), slot) &&
                  (had ? setStretchedPassword(record, slot.stretched, slot.sealed, slot.secret,
                                              wrapping, written)
                       : makeStretchedRecord(slot.stretched, slot.sealed, slot.secret, written,
                                             wrapping, recovery));
      if (!made) {
        sheet.tell("The password could not be set.");
        continue;
      }
      if (!co_await writeRecord(target, written)) {
        sheet.tell("The password could not be saved.");
        continue;
      }
      remember(wrapping);
      keepCheck(slot.stretched);
      base::logInfo("The person's password was %s.", had ? "changed" : "set");
      status = SystemCallError::kSuccess;
      if (recovery.empty()) {
        break;
      }

      // Shown once, until Done.
      sheet.showRecovery(recovery);
      std::fill(recovery.begin(), recovery.end(), '\0');
      co_await sheet.host.window().setSize(sheet.width(), sheet.height());
    }
  }
  sheet.clear();
  co_await sheet.close();
  settingPassword_ = false;
  co_return status;
}

base::Async<SystemCallError> Lock::convert(::VolumeConversion conversion) {
  if (!vfs_) {
    co_return SystemCallError::kNotReady;
  }
  auto target = userTarget();
  if (target.empty()) {
    co_return SystemCallError::kNotFound;
  }
  if (settingPassword_) {
    co_return SystemCallError::kBusy;
  }

  auto asked = vfs_->encryptionRequest();
  asked.setTarget(target.c_str());
  auto state = co_await asked.send();
  if (!state.ok()) {
    co_return state.status();
  }
  auto key = state.results().getKey();
  if (state.results().getConverting()) {
    co_return SystemCallError::kBusy;
  }
  auto encrypting = conversion == ::VolumeConversion::ENCRYPT;
  if (encrypting != !key) {
    co_return SystemCallError::kExists;
  }

  settingPassword_ = true;
  auto record = co_await readRecord(target);
  auto had = hasPassword(record);
  PasswordSheet sheet(executor_, look_,
                      encrypting ? PasswordSheet::Purpose::kEncrypt
                      : (conversion == ::VolumeConversion::DECRYPT)
                          ? PasswordSheet::Purpose::kDecrypt
                          : PasswordSheet::Purpose::kRekey,
                      had);
  auto status = SystemCallError::kBusy;
  if (co_await sheet.show(sheet.title(), window::Role::kTrusted, had ? "current" : "chosen")) {
    status = SystemCallError::kCanceled;
    for (;;) {
      auto answer = co_await sheet.next();
      if (answer == PasswordSheet::Answer::kCanceled) {
        break;
      }
      if (answer == PasswordSheet::Answer::kDone) {
        status = SystemCallError::kSuccess;
        break;
      }

      // The person's key, under the password, or for a first one a new record with a recovery key,
      // sealed to the TPM where there is one.
      auto current = sheet.current();
      auto chosen = sheet.chosen();
      sheet.clear();
      Secret wrapping;
      std::vector<uint8_t> area = record;
      std::string recovery;
      auto opened = false;
      if (had) {
        std::string why;
        auto how = co_await checkCurrent(record, std::move(current), wrapping, why);
        opened = how == Opened::kOpened;
        if (how == Opened::kRefused) {
          sheet.tell("Wrong password.");
        } else if (!opened) {
          sheet.tell(why.empty() ? "Your password record could not be read." : why);
        }
      } else {
        NewSlot slot;
        opened =
            co_await newSlot(std::move(chosen), slot) &&
            makeStretchedRecord(slot.stretched, slot.sealed, slot.secret, area, wrapping, recovery);
        if (opened) {
          keepCheck(slot.stretched);
        } else {
          sheet.tell("Your keys could not be made.");
        }
      }
      std::fill(current.begin(), current.end(), '\0');
      std::fill(chosen.begin(), chosen.end(), '\0');
      if (!opened) {
        continue;
      }
      if (had) {
        remember(wrapping);
      }

      // A slot for a new generation, past every one the record has, written before the volume is
      // given it, so a stop part way leaves the volume under keys the record holds.
      uint16_t generation = 0;
      Secret volumeKey;
      if (conversion != ::VolumeConversion::DECRYPT) {
        auto generations = volumeGenerations(area);
        generation = static_cast<uint16_t>(
            std::max<uint16_t>(key, generations.empty() ? 0 : generations.back()) + 1);
        std::vector<uint8_t> added;
        if (!addVolumeKey(area, wrapping, generation, added, volumeKey)) {
          sheet.tell("A key could not be made.");
          continue;
        }
        area = std::move(added);
      }
      if ((area != record) && !co_await writeRecord(target, area)) {
        sheet.tell("Your keys could not be saved.");
        continue;
      }
      remember(wrapping);
      record = area;
      had = true;

      auto request = vfs_->convertRequest();
      request.setTarget(target.c_str());
      request.setGeneration(generation);
      request.setKey(capnp::Data::Reader(volumeKey.data(), volumeKey.size()));
      auto answered = co_await request.send();
      if (!answered.ok()) {
        base::logError("%s could not be converted (%ld).", target.c_str(),
                       static_cast<long>(answered.status()));
        sheet.tell("Your files could not be converted.");
        continue;
      }
      base::logInfo("%s is being %s.", target.c_str(),
                    encrypting                                    ? "encrypted"
                    : (conversion == ::VolumeConversion::DECRYPT) ? "decrypted"
                                                                  : "given a new key");
      executor_.spawn(followConversion());
      status = SystemCallError::kSuccess;
      if (recovery.empty()) {
        break;
      }

      // Shown once, until Done.
      sheet.showRecovery(recovery);
      std::fill(recovery.begin(), recovery.end(), '\0');
      co_await sheet.host.window().setSize(sheet.width(), sheet.height());
    }
  }
  sheet.clear();
  co_await sheet.close();
  settingPassword_ = false;
  co_return status;
}

void Lock::remember(const Secret &wrapping) {
  if (wrapping.size() != kWrappingKeySize) {
    return;
  }
  person_ = Secret(wrapping.size());
  std::copy(wrapping.data(), wrapping.data() + wrapping.size(), person_.data());
  personKnown_.notify();
}

base::Async<SystemCallError> Lock::storeKey(Secret &into) {
  // Asked before start() has reached the namespace, as KeyAgent at boot may, it waits for it.
  while (!vfs_) {
    co_await personKnown_;
  }

  // Without a user volume, once none is waited for, there is no record, so no key, and nothing to
  // wait for.
  while (!volumesKnown_ || waiting_) {
    co_await personKnown_;
  }
  if (userTarget().empty()) {
    co_return SystemCallError::kNotFound;
  }

  while (!person_.size()) {
    co_await personKnown_;
  }
  co_return lock::storeKey(person_, into) ? SystemCallError::kSuccess
                                          : SystemCallError::kUnexpected;
}

base::Task Lock::followConversion() {
  if (following_ || !vfs_) {
    co_return;
  }
  following_ = true;
  base::Timer timer;
  try {
    timer = base::Timer::create();
  } catch (const std::exception &thrown) {
    base::logWarning("Could not make the conversion's timer (%s).", thrown.what());
    following_ = false;
    co_return;
  }

  for (;;) {
    auto target = userTarget();
    if (target.empty()) {
      break;
    }
    auto asked = vfs_->encryptionRequest();
    asked.setTarget(target.c_str());
    auto state = co_await asked.send();
    if (!state.ok()) {
      break;
    }

    // Finished: the generations nothing on the volume is under any longer leave the record.
    auto results = state.results();
    if (!results.getConverting()) {
      auto below = neededFrom(results.getKey(), false, 0);
      auto record = co_await readRecord(target);
      auto generations = volumeGenerations(record);
      std::vector<uint8_t> pruned;
      if (below && !generations.empty() && (generations.front() < below) &&
          dropVolumeKeys(record, below, pruned) && co_await writeRecord(target, pruned)) {
        base::logInfo("The keys %s no longer uses are gone from its key area.", target.c_str());
      }
      break;
    }

    timer.setAfter(std::chrono::seconds(10), std::chrono::seconds(2));
    if (co_await base::Awaitable(executor_, timer.handle()) != SystemCallError::kSuccess) {
      break;
    }
  }
  following_ = false;
}

class Connection : public rpc::Lock::Service {
public:
  Connection(Lock &lock, bool power, bool keys, bool remote)
      : lock_(lock), power_(power), keys_(keys), remote_(remote) {}

  base::rpc::Handled lock(LockContext context) override {
    auto status = co_await lock_.lockNow();
    status == SystemCallError::kSuccess ? context.reply() : context.fail(status);
  }

  base::rpc::Handled setPassword(SetPasswordContext context) override {
    auto status = remote_ ? SystemCallError::kRemote : co_await lock_.setPassword();
    status == SystemCallError::kSuccess ? context.reply() : context.fail(status);
  }

  base::rpc::Handled sleeping(SleepingContext context) override {
    if (!power_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto status = co_await lock_.sleeping();
    status == SystemCallError::kSuccess ? context.reply() : context.fail(status);
  }

  base::rpc::Handled woke(WokeContext context) override {
    if (!power_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto status = co_await lock_.woke();
    status == SystemCallError::kSuccess ? context.reply() : context.fail(status);
  }

  base::rpc::Handled convert(ConvertContext context) override {
    auto status = remote_ ? SystemCallError::kRemote
                          : co_await lock_.convert(context.params().getConversion());
    status == SystemCallError::kSuccess ? context.reply() : context.fail(status);
  }

  base::rpc::Handled storeKey(StoreKeyContext context) override {
    if (!keys_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    Secret key;
    auto status = co_await lock_.storeKey(key);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setKey(capnp::Data::Reader(key.data(), key.size()));
    context.reply();
  }

private:
  Lock &lock_;
  bool power_;
  bool keys_;

  // Whether the caller belongs to a remote session, for which nobody at the computer is asked.
  bool remote_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Lock &lock) : executor_(executor), lock_(lock) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::erase_if(callers_, [](const Caller &caller) {
      return caller.server->finished() && caller.server->idle();
    });

    auto power = false;
    auto keys = false;
    for (auto scope : context.params().getScopes()) {
      power = power || (std::string_view(scope.cStr()) == kPowerScope);
      keys = keys || (std::string_view(scope.cStr()) == kKeysScope);
    }

    Caller caller;
    caller.connection =
        std::make_unique<Connection>(lock_, power, keys, context.params().getRemote() != 0);
    caller.server = std::make_unique<rpc::Lock::Server>(
        executor_, context.paramHandles.client.take(), *caller.connection);
    caller.server->start();
    callers_.push_back(std::move(caller));
    context.reply();

    // Only once a connection is accepted, the Loader's at boot: a service that opens another while
    // the Loader waits in connect for it deadlocks with the Loader (services/power.md, Batteries
    // and the AC adapter).
    if (!started_) {
      started_ = true;
      executor_.spawn(lock_.start());
    }
    co_return;
  }

private:
  // The server is declared after what it answers through, so it is destroyed first.
  struct Caller {
    std::unique_ptr<Connection> connection;
    std::unique_ptr<rpc::Lock::Server> server;
  };

  base::Executor &executor_;
  Lock &lock_;
  std::vector<Caller> callers_;
  bool started_ = false;
};
} // namespace
} // namespace desktop::lock

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  try {
    desktop::lock::Lock lock(executor);
    desktop::lock::ProviderImplementation provided(executor, lock);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The Lock service stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
