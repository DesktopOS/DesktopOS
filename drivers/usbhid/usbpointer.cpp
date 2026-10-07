/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   USB HID pointer driver
 *   Desktop Drivers
 **********************************************************/
#include "../hid/report.h"
#include "interface.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <cstdint>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <pointer.capnp.h>
#include <pointer.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>

namespace desktop::usb_hid {
namespace {
constexpr size_t kBufferedEvents = 1024;
constexpr uint32_t kReadBatch = 64;

// How many button changes one report may carry before the rest are dropped: three, the number of
// buttons this interface defines.
constexpr size_t kMaximumButtons = 3;

// The button page's buttons, in the specification's numbering.
constexpr uint32_t kUsageButtonLeft = 1;
constexpr uint32_t kUsageButtonRight = 2;
constexpr uint32_t kUsageButtonMiddle = 3;

struct BufferedEvent {
  ::Motion motion = ::Motion::NONE;
  int32_t x = 0;
  int32_t y = 0;
  ::Button button = ::Button::NONE;
  ::ButtonAction action = ::ButtonAction::RELEASE;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;

  bool motionOnly() const {
    return button == ::Button::NONE && scrollVertical == 0 && scrollHorizontal == 0;
  }
};

// One report's contents. A report rather than an event, for the reason pointer.capnp gives: a
// movement and a button press in the same report happened together, and splitting them would invent
// an order.
struct Report {
  ::Motion motion = ::Motion::NONE;
  int32_t x = 0;
  int32_t y = 0;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;

  ::Button button[kMaximumButtons] = {};
  ::ButtonAction action[kMaximumButtons] = {};
  size_t buttons = 0;

  bool empty() const {
    return motion == ::Motion::NONE && !buttons && !scrollVertical && !scrollHorizontal;
  }
};

// The report fields this driver reads. Copies rather than pointers into the descriptor, since only
// a few bit ranges are needed.
struct Layout {
  uint8_t reportId = 0;
  bool hasX = false;
  bool hasY = false;
  bool hasWheel = false;
  bool hasPan = false;
  Field x;
  Field y;
  Field wheel;
  Field pan;
  Field buttons[kMaximumButtons];
  bool hasButton[kMaximumButtons] = {};
};

::Button buttonOf(size_t index) {
  switch (index) {
  case 0:
    return ::Button::LEFT;
  case 1:
    return ::Button::RIGHT;
  default:
    return ::Button::MIDDLE;
  }
}

// Finds the pointing controls in the report that carries a position. A device with several reports
// is read through the one that moves; other reports, such as a mouse's extra keys, are not the
// pointer's concern.
bool describe(const ReportMap &reports, Layout &layout) {
  for (const auto &field : reports.fields()) {
    if (!field.variable || (field.usagePage != kPageGenericDesktop)) {
      continue;
    }
    if ((field.usage == kUsageX) || (field.usage == kUsageY)) {
      layout.reportId = field.reportId;
      break;
    }
  }

  for (const auto &field : reports.fields()) {
    if (!field.variable || (field.reportId != layout.reportId)) {
      continue;
    }

    if (field.usagePage == kPageGenericDesktop) {
      if (field.usage == kUsageX) {
        layout.x = field;
        layout.hasX = true;
      } else if (field.usage == kUsageY) {
        layout.y = field;
        layout.hasY = true;
      } else if (field.usage == kUsageWheel) {
        layout.wheel = field;
        layout.hasWheel = true;
      }
    } else if ((field.usagePage == kPageConsumer) && (field.usage == kUsageAcPan)) {
      layout.pan = field;
      layout.hasPan = true;
    } else if (field.usagePage == kPageButton) {
      switch (field.usage) {
      case kUsageButtonLeft:
        layout.buttons[0] = field;
        layout.hasButton[0] = true;
        break;
      case kUsageButtonRight:
        layout.buttons[1] = field;
        layout.hasButton[1] = true;
        break;
      case kUsageButtonMiddle:
        layout.buttons[2] = field;
        layout.hasButton[2] = true;
        break;
      default:
        break;
      }
    }
  }

  // Two axes and a button. The button indicates a pointer and keeps keyboard interfaces from being
  // published as pointers, the mirror of the keys the keyboard driver checks to exclude tablets.
  return layout.hasX && layout.hasY && layout.hasButton[0];
}

struct BoundDevice {
  explicit BoundDevice(base::Executor &executor) : interface(executor) {}

  Interface interface;
  Layout layout;
  std::deque<BufferedEvent> events;
  base::Channel readyRead;
  base::Channel readyWrite;

  // The device's coordinate range. An absolute device reports in its own units and the compositor
  // scales them to its screen, so the range is reported rather than a pixel size.
  bool absolute = false;
  uint32_t axisWidth = 0;
  uint32_t axisHeight = 0;

  // The absolute device's last position, and whether it has reported one. Kept across reports so a
  // report with no movement can be told from one that moved back.
  int32_t absoluteX = 0;
  int32_t absoluteY = 0;
  bool positioned = false;

  bool down[kMaximumButtons] = {};

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Pointer::Server>> callers;
};

void signalEvents(BoundDevice &device) {
  auto status = base::channelWrite(device.readyWrite.handle(), nullptr, 0, nullptr, 0);
  if ((status != SystemCallError::kSuccess) && (status != SystemCallError::kNotReady)) {
    base::logWarning("%s failed to signal pointer input: %ld.", device.interface.name().c_str(),
                     static_cast<long>(status));
  }
}

void push(BoundDevice &device, const BufferedEvent &event) {
  // A reader only wants the current position, so an unread absolute position is replaced rather
  // than queued. Only absolute: a relative report is a distance, and dropping one would move the
  // pointer incorrectly.
  if (event.motion == ::Motion::ABSOLUTE && event.motionOnly() && !device.events.empty() &&
      device.events.back().motion == ::Motion::ABSOLUTE && device.events.back().motionOnly()) {
    device.events.back() = event;
    return;
  }

  if (device.events.size() == kBufferedEvents) {
    device.events.pop_front();
  }

  device.events.push_back(event);
}

// One report, unless several buttons changed; then the motion goes with the first, since it
// happened once.
void flush(BoundDevice &device, const Report &report) {
  if (report.empty()) {
    return;
  }

  for (size_t emitted = 0; emitted == 0 || emitted < report.buttons; ++emitted) {
    BufferedEvent event;

    if (emitted == 0) {
      event.motion = report.motion;
      event.x = report.x;
      event.y = report.y;
      event.scrollVertical = report.scrollVertical;
      event.scrollHorizontal = report.scrollHorizontal;
    }

    if (emitted < report.buttons) {
      event.button = report.button[emitted];
      event.action = report.action[emitted];
    }

    push(device, event);
  }

  signalEvents(device);
}

// Converts one HID report into this interface's report.
void accept(BoundDevice &device, const uint8_t *bytes, size_t length) {
  const auto &layout = device.layout;

  // A device with several reports sends the others too, with different layouts: reading a keypad's
  // report as a position would move the pointer arbitrarily. A report shorter than the descriptor
  // says has the same problem, with unread axes reading as zero.
  if ((device.interface.identifier() != layout.reportId) ||
      (length < device.interface.reports().length(layout.reportId))) {
    return;
  }

  Report report;
  auto x = fieldValue(layout.x, bytes, length);
  auto y = fieldValue(layout.y, bytes, length);

  if (device.absolute) {
    // Offset from the axis minimum, since this interface reports a range starting at zero and the
    // device may start anywhere.
    auto placeX =
        std::clamp(x - layout.x.logicalMinimum, 0, static_cast<int32_t>(device.axisWidth) - 1);
    auto placeY =
        std::clamp(y - layout.y.logicalMinimum, 0, static_cast<int32_t>(device.axisHeight) - 1);
    if (!device.positioned || (placeX != device.absoluteX) || (placeY != device.absoluteY)) {
      report.motion = ::Motion::ABSOLUTE;
      report.x = placeX;
      report.y = placeY;
      device.absoluteX = placeX;
      device.absoluteY = placeY;
      device.positioned = true;
    }
  } else if (x || y) {
    report.motion = ::Motion::RELATIVE;
    report.x = x;
    report.y = y;
  }

  if (layout.hasWheel) {
    report.scrollVertical = fieldValue(layout.wheel, bytes, length);
  }
  if (layout.hasPan) {
    report.scrollHorizontal = fieldValue(layout.pan, bytes, length);
  }

  for (size_t i = 0; i < kMaximumButtons; ++i) {
    if (!layout.hasButton[i]) {
      continue;
    }
    auto down = fieldValue(layout.buttons[i], bytes, length) != 0;
    if (down == device.down[i]) {
      continue;
    }
    device.down[i] = down;
    report.button[report.buttons] = buttonOf(i);
    report.action[report.buttons] = down ? ::ButtonAction::PRESS : ::ButtonAction::RELEASE;
    ++report.buttons;
  }

  flush(device, report);
}

// Releases every button held down, for a reader that will hear nothing more about them: a reader
// that saw a press must see its release, or the button stays down indefinitely.
void releaseHeld(BoundDevice &device) {
  Report report;
  for (size_t i = 0; i < kMaximumButtons; ++i) {
    if (device.down[i]) {
      device.down[i] = false;
      report.button[report.buttons] = buttonOf(i);
      report.action[report.buttons] = ::ButtonAction::RELEASE;
      ++report.buttons;
    }
  }
  flush(device, report);
}

base::Task pump(BoundDevice &device) {
  while (device.interface.online()) {
    auto length = co_await device.interface.read();
    if (!device.interface.online()) {
      break;
    }
    if (length) {
      accept(device, device.interface.report(), length);
    }
  }

  releaseHeld(device);
}
} // namespace

class PointerService : public rpc::Pointer::Service {
public:
  PointerService(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}

  base::rpc::Handled axes(AxesContext context) override {
    context.results().setAbsolute(device_.absolute);
    context.results().setWidth(device_.axisWidth);
    context.results().setHeight(device_.axisHeight);
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto wanted = context.params().getCount();
    if (!wanted) {
      context.results().initEvents(0);
      context.reply();
      co_return;
    }
    if (wanted > kReadBatch) {
      wanted = kReadBatch;
    }

    while (device_.events.empty()) {
      auto status = co_await base::Awaitable(executor_, device_.readyRead.handle());
      if (status != SystemCallError::kSuccess) {
        context.fail(status);
        co_return;
      }

      size_t bytes = 0;
      size_t handles = 0;
      status = base::channelRead(device_.readyRead.handle(), nullptr, &bytes, nullptr, &handles);
      if ((status != SystemCallError::kSuccess) && (status != SystemCallError::kNotReady)) {
        context.fail(status);
        co_return;
      }
    }

    // Consume the transition signal when the data was already present before this call began.
    size_t bytes = 0;
    size_t handles = 0;
    (void)base::channelRead(device_.readyRead.handle(), nullptr, &bytes, nullptr, &handles);

    auto count = wanted < device_.events.size() ? wanted : device_.events.size();
    auto events = context.results().initEvents(static_cast<unsigned>(count));
    for (size_t i = 0; i < count; ++i) {
      const auto &event = device_.events.front();
      events[i].setMotion(event.motion);
      events[i].setX(event.x);
      events[i].setY(event.y);
      events[i].setButton(event.button);
      events[i].setAction(event.action);
      events[i].setScrollVertical(event.scrollVertical);
      events[i].setScrollHorizontal(event.scrollHorizontal);
      device_.events.pop_front();
    }

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
};

class PointerDeviceServer : public rpc::DeviceProvider::Service {
public:
  PointerDeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device), service_(executor, device) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (!device_.interface.online()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto server = std::make_unique<rpc::Pointer::Server>(
        executor_, context.paramHandles.client.take(), service_);
    server->start();
    device_.callers.push_back(std::move(server));
    context.reply();
    co_return;
  }

  // A button held as the machine sleeps is released, since the device's power-on state after
  // waking is every button up, and it reports nothing until one changes.
  base::rpc::Handled suspend(SuspendContext context) override {
    releaseHeld(device_);
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    (void)co_await device_.interface.resume();
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    device_.interface.detach();
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  BoundDevice &device_;
  PointerService service_;
};

class UsbPointer : public rpc::DriverProvider::Service {
public:
  explicit UsbPointer(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto device = std::make_unique<BoundDevice>(executor_);
    std::string name = context.params().getDevice().getName().cStr();
    if (!(co_await device->interface.open(name, context.paramHandles.transport.take()))) {
      device->interface.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!describe(device->interface.reports(), device->layout)) {
      device->interface.detach();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Absolute is decided by the axis, not by whether the device reports anything relative: a
    // tablet reports its wheel as relative while its position is absolute.
    device->absolute = !device->layout.x.relative;
    if (device->absolute) {
      auto width = static_cast<int64_t>(device->layout.x.logicalMaximum) -
                   device->layout.x.logicalMinimum + 1;
      auto height = static_cast<int64_t>(device->layout.y.logicalMaximum) -
                    device->layout.y.logicalMinimum + 1;

      // An absolute device whose axes describe no range cannot be scaled to a screen, so it is
      // declined rather than guessed.
      if ((width < 2) || (height < 2) || (width > 0xffffffff) || (height > 0xffffffff)) {
        device->interface.detach();
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      device->axisWidth = static_cast<uint32_t>(width);
      device->axisHeight = static_cast<uint32_t>(height);
    }

    auto signal = base::Channel::create();
    device->readyRead = std::move(signal.first);
    device->readyWrite = std::move(signal.second);

    executor_.spawn(pump(*device));
    auto pair = base::Channel::create();
    servers_.push_back(std::make_unique<PointerDeviceServer>(executor_, *device));
    device->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    device->providerServer->start();

    if (device->absolute) {
      base::logInfo("Took %s: USB pointer %04x:%04x, absolute in %ux%u.", name.c_str(),
                    device->interface.vendor(), device->interface.product(), device->axisWidth,
                    device->axisHeight);
    } else {
      base::logInfo("Took %s: USB pointer %04x:%04x, relative.", name.c_str(),
                    device->interface.vendor(), device->interface.product());
    }
    context.handles.provider = std::move(pair.second);
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<PointerDeviceServer>> servers_;
};

class PointerProvider : public rpc::Provider::Service {
public:
  PointerProvider(base::Executor &executor, UsbPointer &driver)
      : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  UsbPointer &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::usb_hid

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

  desktop::usb_hid::UsbPointer driver(executor);
  desktop::usb_hid::PointerProvider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
