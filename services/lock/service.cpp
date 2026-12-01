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
#include <initializer_list>
#include <keyboard.capnp.h>
#include <lock.capnp.h>
#include <lock.rpc.h>
#include <memory>
#include <openssl/rand.h>
#include <optional>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <ui/appearance.h>
#include <ui/fonts.h>
#include <ui/host.h>
#include <ui/paint.h>
#include <unistd.h>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <window.capnp.h>
#include <window.rpc.h>

// The Lock service: the lock screen, which takes the person's password, and setting that password
// on the trusted path. The compositor keeps the session locked (Compositor.lock); this asks for the
// password and unlocks it. The password is kept as the slots of the user volume's key area, which
// wrap the person's key, sealed to the machine's TPM where it has one. See services/lock.md.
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

// The windows' widths and the room their parts take, in logical units, as Policy's sheets: a
// captioned field is its caption, a gap and its box (library/ui/README.md). Each part is its height
// at the default font and the lines of text or controls in it, each of which grows with the text.
struct Part {
  uint32_t height;
  uint32_t lines = 1;
  constexpr Part operator*(uint32_t count) const { return {height * count, lines * count}; }
};
constexpr uint32_t kWidth = 360;
constexpr uint32_t kPadding = 16;
constexpr uint32_t kGap = 4;
constexpr Part kLine{18};
constexpr Part kHeading{18};
constexpr Part kButtons{22};
constexpr Part kField{18 + kGap + 22, 2};

// The height of a window whose column stacks `parts`, kGap apart, inside its padding, with each of
// their lines `growth` taller.
uint32_t stacked(float growth, std::initializer_list<Part> parts) {
  uint32_t height = 2 * kPadding;
  for (auto part : parts) {
    height += part.height + part.lines * static_cast<uint32_t>(growth);
  }
  return height + kGap * static_cast<uint32_t>(parts.size() > 1 ? parts.size() - 1 : 0);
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

  // How much taller than at the default font each line is (Fonts::growth).
  float growth() { return open() ? fonts.growth() : 0; }
};

// The edge both windows draw, having no frame, as Policy's sheets do.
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

// A window of one of the forms below: shown, answered through `submit`, and closed with finish().
class Form {
public:
  Form(base::Executor &executor, Look &look, std::function<ui::Element()> view)
      : look_(look), waiters_(executor), host(executor, std::move(view), look.fonts, look.pictures,
                                              look.appearance.current().colors, options()) {}
  virtual ~Form() = default;
  Form(const Form &) = delete;
  Form &operator=(const Form &) = delete;

  // Opens the window as `role` at `height` and focuses `focus`. False if it could not be shown.
  base::Async<bool> show(const char *title, window::Role role, uint32_t height, const char *focus) {
    if (!look_.open() || !co_await host.window().open(title, role)) {
      co_return false;
    }
    co_await host.window().setSize(kWidth, height);
    if (!host.start()) {
      co_return false;
    }
    if (const auto *found = host.tree().find(focus)) {
      host.tree().focusOn(found->id);
    }
    host.invalidate();
    co_return true;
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
  base::Async<bool> run(const char *title, window::Role role, uint32_t height, const char *focus) {
    auto shown = co_await show(title, role, height, focus);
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
  // How much taller than at the default font each line of the window is.
  float lineGrowth() const { return look_.growth(); }
  virtual void escaped() {}

private:
  ui::WindowHost::Options options() {
    ui::WindowHost::Options options;
    options.name = "lock";
    options.padding = kPadding;
    // Only the person may answer.
    options.automation = false;
    options.intercept = [this](const window::Event &event) {
      if ((event.kind == window::Input::kKey) &&
          (event.key == static_cast<uint16_t>(::Key::ESCAPE)) &&
          (event.keyAction == static_cast<uint8_t>(::KeyAction::PRESS))) {
        escaped();
        return true;
      }
      return false;
    };
    options.decorate = [this](SkCanvas &canvas, ui::Faces &, const window::Configuration &) {
      drawEdge(canvas, look_.appearance.current().colors);
    };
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

// The lock screen, in the compositor's lock window, which shows only while the session is locked.
//
// At boot, while the user volume is locked, it asks for the password of `volume`, that volume's
// label, which unlocks the volume as well as the session. Either way the recovery key may be typed
// in place of the password.
class LockScreen : public Form {
public:
  LockScreen(base::Executor &executor, Look &look, Lock &lock, bool password, std::string volume)
      : Form(executor, look, [this] { return view(); }), lock_(lock), password_(password),
        volume_(std::move(volume)) {}

  uint32_t height() const {
    auto growth = lineGrowth();
    return password_ ? stacked(growth, {kHeading, kLine, kField, kLine, kButtons})
                     : stacked(growth, {kHeading, kLine, kLine, kButtons});
  }

  void tell(std::string message) {
    message_ = std::move(message);
    host.invalidate();
  }

private:
  ui::Element view();
  void attempt();

  Lock &lock_;
  bool password_;
  std::string volume_;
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
      : Form(executor, look, [this] { return view(); }), purpose_(purpose), current_(current),
        waiters_(executor) {}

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
  uint32_t height() const {
    auto growth = lineGrowth();
    if (!recovery_.empty()) {
      return stacked(growth, {kHeading, kLine * 3, kLine, kButtons});
    }
    if (!choosing()) {
      return stacked(growth, {kHeading, kLine, kField, kLine, kButtons});
    }
    return current_ ? stacked(growth, {kHeading, kLine, kField, kField, kField, kLine, kButtons})
                    : stacked(growth, {kHeading, kLine, kField, kField, kLine, kButtons});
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
  void escaped() override { answer(Answer::kCanceled); }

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
  explicit Lock(base::Executor &executor) : executor_(executor), personKnown_(executor) {}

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
  // key, which opens the person's record: the user volume first, at boot, then the session. With
  // no password set, anything unlocks the session.
  void attempt(std::string typed, bool recovery);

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
  // a TPM that seals, what it sealed and the secret it sealed. Without one the slot is the
  // password's alone.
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
  base::Task tryUnlock(std::string typed, bool recovery);

  // Follows a conversion of the user volume until it finishes, asking every ten seconds, and then
  // drops the key area's slots of the generations it left, as it does at once for one finished
  // already. One at a time.
  base::Task followConversion();
  bool following_ = false;

  // The user volume, if it is locked, by its mount point and label, which unlocking at boot opens.
  base::Async<bool> findLockedUser();

  // The user volume's mount point, from /User, or empty without one.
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

  // The person's record as the lock screen read it, and at boot the locked user volume it is on.
  std::vector<uint8_t> record_;
  std::string volumeTarget_;
  std::string volumeLabel_;
  bool attempting_ = false;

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
  // password made it, and storeKey's callers waiting for it, and for start() to reach the
  // namespace.
  void remember(const Secret &wrapping);
  Secret person_;
  base::Waiters personKnown_;
};

ui::Element LockScreen::view() {
  std::vector<ui::Element> rows;
  auto booting = !volume_.empty();
  rows.push_back(
      ui::label("title", booting ? "Unlock " + volume_ : "Locked", ui::LabelStyle::Heading));
  rows.push_back(ui::label("introduction",
                           !password_  ? "No password is set. Press Enter to unlock the session."
                           : recovery_ ? "Type your recovery key."
                           : booting   ? "Type your password to unlock your files."
                                       : "Type your password to unlock the session."));
  if (password_) {
    rows.push_back(ui::field("password", recovery_ ? "Recovery key" : "Password", typed_.bind(),
                             {.secret = !recovery_}));
  }
  rows.push_back(ui::label("message", message_, ui::LabelStyle::Secondary));
  std::vector<ui::Element> answer;
  if (password_) {
    answer.push_back(ui::button("recovery", recovery_ ? "Use the Password" : "Use the Recovery Key",
                                {lifetime.token(), [this] {
                                   recovery_ = !recovery_;
                                   typed_.set({});
                                   message_.clear();
                                   if (const auto *field = host.tree().find("password")) {
                                     host.tree().focusOn(field->id);
                                   }
                                   host.invalidate();
                                 }}));
  }
  answer.push_back(ui::spacer("gap"));
  answer.push_back(
      ui::defaultButton("unlock", "Unlock", {lifetime.token(), [this] { attempt(); }}));
  rows.push_back(ui::row("answer", std::move(answer)));
  return ui::column("screen", std::move(rows));
}

void LockScreen::attempt() {
  auto typed = typed_.get();
  typed_.set({});
  host.invalidate();
  lock_.attempt(std::move(typed), recovery_);
}

ui::Element PasswordSheet::view() {
  std::vector<ui::Element> rows;
  if (!recovery_.empty()) {
    rows.push_back(ui::label("title", "Your recovery key", ui::LabelStyle::Heading));
    rows.push_back(ui::paragraph(
        "introduction",
        "Write this down and keep it apart from this machine. It unlocks your files if the "
        "password is lost, and is not shown again:"));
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
    introduction = current_ ? "They stay usable while they are encrypted."
                            : "It unlocks the session and your files.";
    action = "Encrypt";
    break;
  case Purpose::kDecrypt:
    introduction = "Anyone with the disk can then read them.";
    action = "Decrypt";
    break;
  case Purpose::kRekey:
    introduction = "If your password or recovery key leaked.";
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
                                                tell("The two new passwords differ.");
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

  // At boot an encrypted user volume holds the session back until its password is typed here. One
  // in the clear with a password set lets the session start, covered, until it is: the person's key
  // it opens is what the key store is encrypted under.
  if (co_await findLockedUser()) {
    base::logInfo("Asking for the password of %s before the session starts.", volumeLabel_.c_str());
    (void)co_await lockNow();
  } else if (hasPassword(co_await readRecord(userTarget()))) {
    base::logInfo("Asking for the password before the session starts.");
    (void)co_await lockNow();
  }
}

base::Async<bool> Lock::findLockedUser() {
  volumeTarget_.clear();
  volumeLabel_.clear();
  auto mounts = co_await vfs_->mountsRequest().send();
  if (mounts.ok()) {
    for (auto mount : mounts.results().getMounts()) {
      if (mount.getUser() && mount.getLocked()) {
        volumeTarget_ = mount.getTarget().cStr();
        volumeLabel_ = mount.getLabel().cStr();
      }
    }
  }
  co_return !volumeTarget_.empty();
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
  auto booting = co_await findLockedUser();
  record_ = co_await readRecord(booting ? volumeTarget_ : userTarget());
  screen_ = std::make_unique<LockScreen>(executor_, look_, *this, booting || hasPassword(record_),
                                         booting ? volumeLabel_ : std::string());
  auto shown = !locked_ ||
               co_await screen_->run("Locked", window::Role::kLock, screen_->height(), "password");
  if (!shown) {
    base::logWarning("The lock screen could not be shown; the session stays covered until it is "
                     "locked again.");
  }
  screen_.reset();
  record_.clear();
  showing_ = false;

  // Locked again while the last screen closed.
  if (shown && locked_ && !coveredForSleep_) {
    executor_.spawn(showScreen());
  }
}

void Lock::attempt(std::string typed, bool recovery) {
  if (attempting_) {
    return;
  }
  attempting_ = true;
  executor_.spawn(tryUnlock(std::move(typed), recovery));
}

base::Task Lock::tryUnlock(std::string typed, bool recovery) {
  auto tell = [this](std::string message) {
    if (screen_) {
      screen_->tell(std::move(message));
    }
  };
  auto booting = !volumeTarget_.empty();
  auto target = booting ? volumeTarget_ : userTarget();
  auto now = clockNow(Clock::kMonotonic);
  if (now < retryAt_) {
    tell("Wait " + std::to_string((retryAt_ - now + 999'999) / 1'000'000) +
         " s before trying again.");
  } else if (!booting && !hasPassword(record_)) {
    (void)co_await compositor_->unlockRequest().send();
  } else {
    Secret wrapping;
    Stretched stretched;
    std::string why;
    auto opened = Opened::kFailed;
    if (recovery) {
      opened = openRecovery(record_, typed, wrapping);
    } else if (booting) {
      opened = co_await openWithPassword(record_, typed, wrapping, stretched, why);
    } else {
      opened = co_await checkCurrent(record_, typed, wrapping, why);
    }
    std::fill(typed.begin(), typed.end(), '\0');
    if (opened == Opened::kRefused) {
      auto backoff = std::min(kMostBackoff, kFirstBackoff << std::min(wrong_, 5u));
      ++wrong_;
      retryAt_ = clockNow(Clock::kMonotonic) + backoff;
      tell(!why.empty() ? why
           : recovery   ? "That is not the recovery key."
                        : "That is not the password.");
    } else if (opened != Opened::kOpened) {
      base::logError("The person's record could not be opened (%d); the session stays locked.",
                     static_cast<int>(opened));
      tell(why.empty() ? "The password could not be checked." : why);
    } else {
      wrong_ = 0;
      remember(wrapping);
      if (stretched.key.size()) {
        keepCheck(stretched);
      }
      auto unlocked = true;

      // At boot, the user volume's keys, oldest generation first, then the session.
      if (booting) {
        std::vector<VolumeKey> keys;
        unlocked = (volumeKeys(record_, wrapping, keys) == Opened::kOpened) && !keys.empty();
        for (const auto &key : keys) {
          auto request = vfs_->unlockRequest();
          request.setTarget(volumeTarget_.c_str());
          request.setGeneration(key.generation);
          request.setKey(capnp::Data::Reader(key.key.data(), key.key.size()));
          auto answered = co_await request.send();
          if (!answered.ok()) {
            base::logError("%s did not take its key (%ld).", volumeTarget_.c_str(),
                           static_cast<long>(answered.status()));
            unlocked = false;
            break;
          }
        }
        if (!unlocked) {
          tell("Your files could not be unlocked.");
        } else {
          base::logInfo("%s is unlocked.", volumeLabel_.c_str());
          volumeTarget_.clear();
          executor_.spawn(followConversion());
        }
      }
      if (unlocked) {
        auto answered = co_await compositor_->unlockRequest().send();
        if (!answered.ok()) {
          base::logError("Unlocking the session failed with %ld.",
                         static_cast<long>(answered.status()));
        }

        // The recovery key stands in for a password forgotten or sealed to a TPM that no longer
        // opens it, so another is asked for; a password the TPM did not seal is sealed now.
        if (recovery) {
          executor_.spawn(resetPassword());
        } else if (stretched.key.size() && !stretched.sealed) {
          executor_.spawn(sealToTpm(target, std::move(stretched)));
        }
      }
    }
  }
  attempting_ = false;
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
      why = "This machine has no TPM. Use the recovery key.";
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
        why = "Wrong password: " + std::to_string(lockout.most - lockout.failures) +
              " more and the TPM waits.";
      }
      co_return Opened::kRefused;
    case Unsealed::kLockedOut:
      why = (co_await tpm->lockout(lockout) && lockout.interval)
                ? "The TPM waits " + std::to_string((lockout.interval + 59) / 60) +
                      " min. Use the recovery key."
                : std::string("The TPM is waiting. Use the recovery key.");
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
    why = "Your record could not be read.";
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
  if (co_await sheet.show(sheet.title(), window::Role::kTrusted, sheet.height(), "chosen")) {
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
  char target[256];
  auto length = readlink("/User", target, sizeof(target) - 1);
  if (length <= 0) {
    return {};
  }
  return std::string(target, static_cast<size_t>(length));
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
  if (co_await sheet.show(sheet.title(), window::Role::kTrusted, sheet.height(),
                          had ? "current" : "chosen")) {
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
          sheet.tell((opened == Opened::kRefused) ? "That is not the current password."
                     : why.empty()                ? "Your record could not be read."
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
      co_await sheet.host.window().setSize(kWidth, sheet.height());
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
  if (co_await sheet.show(sheet.title(), window::Role::kTrusted, sheet.height(),
                          had ? "current" : "chosen")) {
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
          sheet.tell("That is not your password.");
        } else if (!opened) {
          sheet.tell(why.empty() ? "Your record could not be read." : why);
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
      co_await sheet.host.window().setSize(kWidth, sheet.height());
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

  // Without a user volume there is no record, so no key, and nothing to wait for.
  auto mounts = co_await vfs_->mountsRequest().send();
  auto user = false;
  if (mounts.ok()) {
    for (auto mount : mounts.results().getMounts()) {
      user = user || mount.getUser();
    }
  }
  if (!user) {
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
  Connection(Lock &lock, bool power, bool keys) : lock_(lock), power_(power), keys_(keys) {}

  base::rpc::Handled lock(LockContext context) override {
    auto status = co_await lock_.lockNow();
    status == SystemCallError::kSuccess ? context.reply() : context.fail(status);
  }

  base::rpc::Handled setPassword(SetPasswordContext context) override {
    auto status = co_await lock_.setPassword();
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
    auto status = co_await lock_.convert(context.params().getConversion());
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
    caller.connection = std::make_unique<Connection>(lock_, power, keys);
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
