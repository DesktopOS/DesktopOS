/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel GPIO controller driver
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"
#include "../gpio.h"

#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <gpio.capnp.h>
#include <gpio.rpc.h>
#include <map>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>

// The GPIO controller in Intel's processors since Meteor Lake, described by _DSD properties rather
// than a table per processor (ACPI _CID INTC105F; this laptop's _HID is INTC10EC). Each of its
// communities is a separate ACPI device with its own registers, and on the XPS 13 every one raises
// the same wired line, so the Device Manager offers the second and later with the line's number and
// no handle, and one pump serves every community on a line. As with AmdGpio, pins are served as
// interrupts to the drivers of the devices wired to them; nothing drives a pin as an output or
// changes its function.
//
// The register layout and order of operations follow Linux's pinctrl-intel.c and
// pinctrl-intel-platform.c (GPL-2.0), the description of these registers this was written from: it
// takes offsets, bit positions and sequence, and none of their code. See drivers/i2c.md.
namespace desktop::intel_gpio {
namespace {
constexpr size_t kPageSize = 0x1000;

// A community's fixed registers: its revision, which says what its pads' registers hold, and where
// the pads' configuration starts.
constexpr size_t kRevision = 0x000;
constexpr unsigned kRevisionShift = 16;
constexpr size_t kPadBase = 0x00c;

// From revision 0x92 each pad has four configuration registers rather than two (debounce among
// them), and from 0x110 each pad's ownership is a register of its own rather than four bits.
constexpr uint32_t kRevisionFourRegisters = 0x92;
constexpr uint32_t kRevisionWideOwnership = 0x110;

// A pad's first configuration register.
constexpr uint32_t kEventMask = 0x3u << 25;
constexpr uint32_t kEventLevel = 0x0u << 25;
constexpr uint32_t kEventEdge = 0x1u << 25;
constexpr uint32_t kInvert = 1u << 23;
constexpr uint32_t kRouteIoApic = 1u << 20;
constexpr uint32_t kRouteSci = 1u << 19;
constexpr uint32_t kRouteSmi = 1u << 18;
constexpr uint32_t kRouteNmi = 1u << 17;
constexpr uint32_t kRoutes = kRouteIoApic | kRouteSci | kRouteSmi | kRouteNmi;
constexpr uint32_t kModeMask = 0xfu << 10;
constexpr uint32_t kReceiveDisabled = 1u << 9;
constexpr uint32_t kTransmitDisabled = 1u << 8;
constexpr uint32_t kReceiveState = 1u << 1;
constexpr uint32_t kTransmitState = 1u << 0;

// A pad group's status and enable registers cover up to 32 pads.
constexpr unsigned kGroupLimit = 32;

// What claim asks of a pad's configuration.
uint32_t configured(uint32_t value, bool level, bool activeLow) {
  value &= ~(kEventMask | kInvert | kRoutes | kModeMask | kReceiveDisabled);
  value |= kTransmitDisabled | (level ? kEventLevel : kEventEdge);
  if (activeLow) {
    value |= kInvert;
  }
  return value;
}

// The parts of a pad's configuration that decide how it interrupts, for comparing a locked pad's
// with what a claim asks.
constexpr uint32_t kInterruptFields = kEventMask | kInvert | kRoutes | kModeMask | kReceiveDisabled;
} // namespace

// One community: a register window, its pad groups, and the pins claimed in it.
class Community {
public:
  struct Group {
    std::string name;
    // Its pins, numbered from zero across the community in group order, as firmware's GpioInt
    // numbers them and Linux's gpio_base matching gives them.
    uint16_t base = 0;
    uint16_t size = 0;
    // Its index among the community's status, enable and ownership registers, and the first of
    // its four-bit ownership registers where the community packs eight pads to one.
    unsigned index = 0;
    unsigned ownershipIndex = 0;
    // What its enable register holds: only this driver writes it, so an interrupt reads the status
    // of just the groups with a pin enabled, and nothing else. Reads of a community's registers go
    // through the sideband and take microseconds each on the XPS 13.
    uint32_t enabled = 0;
  };

  Community(std::string name, base::Pageset pages)
      : name_(std::move(name)), pages_(std::move(pages)) {}

  const std::string &name() const { return name_; }
  uint16_t pins() const { return pins_; }
  uint32_t revision() const { return revision_; }
  const std::vector<Group> &groups() const { return groups_; }

  // Maps the window and lays out the groups from the _DSD's properties. False, with `reason`, for
  // a description this cannot follow.
  bool attach(::Device::Reader description, const drivers::DeviceProperties &properties,
              const std::vector<drivers::DeviceProperties> &children, std::string &reason) {
    auto offset = static_cast<size_t>(description.getRegisterOffset());
    auto size = static_cast<size_t>(description.getRegisterSize());
    auto extent = ((offset + size) + kPageSize - 1) & ~(kPageSize - 1);
    if (!pages_.valid() || !size) {
      reason = "it arrived without its registers";
      return false;
    }

    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
    registers_ = reinterpret_cast<volatile uint8_t *>(
                     mapping_.map(pages_, extent, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, mapping_.start())) +
                 offset;
    size_ = size;

    auto value = read(kRevision);
    if (value == ~0u) {
      reason = "its registers read as all ones";
      return false;
    }
    revision_ = value >> kRevisionShift;
    padStride_ = revision_ >= kRevisionFourRegisters ? 16 : 8;
    wideOwnership_ = revision_ >= kRevisionWideOwnership;
    padBase_ = read(kPadBase);

    auto offsetOf = [&](const char *property, size_t &into) {
      auto found = properties.integers.find(property);
      if (found == properties.integers.end()) {
        reason = std::string("its _DSD has no ") + property;
        return false;
      }
      into = static_cast<size_t>(found->second);
      return true;
    };
    if (!offsetOf("intc-gpio-pad-ownership-offset", ownership_) ||
        !offsetOf("intc-gpio-pad-configuration-lock-offset", lock_) ||
        !offsetOf("intc-gpio-host-software-pad-ownership-offset", hostOwnership_) ||
        !offsetOf("intc-gpio-gpi-interrupt-status-offset", status_) ||
        !offsetOf("intc-gpio-gpi-interrupt-enable-offset", enable_)) {
      return false;
    }

    unsigned ownershipIndex = 0;
    for (size_t index = 0; index < children.size(); ++index) {
      const auto &child = children[index];
      auto count = child.integers.find("intc-gpio-pad-count");
      if ((count == child.integers.end()) || !count->second || (count->second > kGroupLimit)) {
        reason = "a pad group has no usable pad count";
        return false;
      }

      Group group;
      auto named = child.strings.find("intc-gpio-group-name");
      group.name = named != child.strings.end() ? named->second : std::to_string(index);
      group.base = pins_;
      group.size = static_cast<uint16_t>(count->second);
      group.index = static_cast<unsigned>(index);
      group.ownershipIndex = ownershipIndex;
      ownershipIndex += (group.size + 7) / 8;
      pins_ = static_cast<uint16_t>(pins_ + group.size);

      // Linux takes the pads' place from the community's own register and ignores this; a
      // disagreement is worth knowing about.
      auto at = child.integers.find("intc-gpio-group-offset");
      if ((at != child.integers.end()) &&
          (at->second != padBase_ + uint64_t{group.base} * padStride_)) {
        base::logWarning("%s's group %s is at %llx by its _DSD and %llx by its registers.",
                         name_.c_str(), group.name.c_str(),
                         static_cast<unsigned long long>(at->second),
                         static_cast<unsigned long long>(padBase_ + group.base * padStride_));
      }
      groups_.push_back(std::move(group));
    }

    if (groups_.empty()) {
      reason = "its _DSD names no pad groups";
      return false;
    }
    if ((padBase_ + size_t{pins_} * padStride_ > size_) || (enable_ + groups_.size() * 4 > size_) ||
        (status_ + groups_.size() * 4 > size_)) {
      reason = "its pads lie outside its registers";
      return false;
    }

    // As Linux does at startup: every pin's interrupt held and its status cleared, so none
    // interrupts until a consumer claims it.
    for (auto &group : groups_) {
      group.enabled = 0;
      write(enable_ + group.index * 4, 0);
      write(status_ + group.index * 4, ~0u);
    }
    return true;
  }

  // Configures a pin as an interrupt and enables it. kOutOfBounds for a pin the community does not
  // have, kExists for one claimed, and kAccessDenied for one firmware or another agent owns.
  SystemCallError claim(uint16_t pin, bool level, bool activeLow, base::Event event) {
    auto *group = groupOf(pin);
    if (!group) {
      return SystemCallError::kOutOfBounds;
    }
    if (auto held = claimed_.find(pin); held != claimed_.end()) {
      if (!drivers::claimEnded(held->second.event)) {
        return SystemCallError::kExists;
      }
      claimed_.erase(held);
    }

    auto offset = static_cast<unsigned>(pin - group->base);
    if (!ownedByHost(*group, offset)) {
      base::logError("%s's pin %u (%s_%u) belongs to another agent.", name_.c_str(), pin,
                     group->name.c_str(), offset);
      return SystemCallError::kAccessDenied;
    }

    // In ACPI mode a pad's status register never changes, so it cannot interrupt here; Linux
    // refuses such a pad the same way.
    if (!(read(hostOwnership_ + group->index * 4) & (1u << offset))) {
      base::logError("%s's pin %u (%s_%u) is in ACPI mode, so it cannot be an interrupt here.",
                     name_.c_str(), pin, group->name.c_str(), offset);
      return SystemCallError::kAccessDenied;
    }

    auto pad = padBase_ + size_t{pin} * padStride_;
    auto value = read(pad);
    auto wanted = configured(value, level, activeLow);
    if (locked(*group, offset)) {
      // Firmware locked the pad's configuration, which ignores writes, so its trigger is checked
      // rather than set. The XPS 13's touchpad pad is locked as level-triggered, inverted.
      if ((value & kInterruptFields) != (wanted & kInterruptFields)) {
        base::logWarning("%s's pin %u (%s_%u) is locked as %08x, which is not %s and active %s; "
                         "taking it as it is.",
                         name_.c_str(), pin, group->name.c_str(), offset, value,
                         level ? "level-triggered" : "edge-triggered", activeLow ? "low" : "high");
      }
    } else if (value != wanted) {
      write(pad, wanted);
    }

    claimed_.emplace(pin, Claim{.event = std::move(event), .level = level, .activeLow = activeLow});
    unmask(*group, offset);
    return SystemCallError::kSuccess;
  }

  // The level a pin reads now: what it drives if its transmitter is on, as Linux's intel_gpio_get
  // takes it, otherwise what it receives. Reading needs no ownership. kOutOfBounds for a pin the
  // community does not have.
  SystemCallError level(uint16_t pin, bool &high) {
    if (!groupOf(pin)) {
      return SystemCallError::kOutOfBounds;
    }
    auto value = read(padBase_ + size_t{pin} * padStride_);
    high = (value & (value & kTransmitDisabled ? kReceiveState : kTransmitState)) != 0;
    return SystemCallError::kSuccess;
  }

  bool acknowledge(uint16_t pin) {
    auto *group = groupOf(pin);
    if (!group || !claimed_.contains(pin)) {
      return false;
    }
    unmask(*group, static_cast<unsigned>(pin - group->base));
    return true;
  }

  // Holds each pin that fired and tells its consumer, holding and dropping any nobody claimed.
  // True if any was pending.
  bool service() {
    auto found = false;
    for (auto &group : groups_) {
      if (!group.enabled) {
        continue;
      }
      auto pending = read(status_ + group.index * 4) & group.enabled;
      if (group.size < kGroupLimit) {
        pending &= (1u << group.size) - 1;
      }

      for (unsigned offset = 0; pending; ++offset) {
        if (!(pending & (1u << offset))) {
          continue;
        }
        pending &= ~(1u << offset);
        found = true;

        // Held until acknowledged, then its status cleared, so a level still asserted sets it
        // again for the acknowledgment to find.
        mask(group, offset);
        write(status_ + group.index * 4, 1u << offset);

        auto pin = static_cast<uint16_t>(group.base + offset);
        auto claim = claimed_.find(pin);
        if (claim == claimed_.end()) {
          base::logInfo("%s's pin %u interrupted with nothing to tell; leaving it off.",
                        name_.c_str(), pin);
          continue;
        }
        if (!claim->second.event.signalPeer(0, drivers::kGpioFired)) {
          base::logInfo("%s's pin %u's consumer is gone; leaving it off.", name_.c_str(), pin);
          claimed_.erase(claim);
        }
      }
    }
    return found;
  }

  // The enables are kept across a suspend in the groups; the pads' configuration is firmware's or
  // claim's, and resume sets claimed pins up again.
  void resume() {
    for (auto &[pin, claim] : claimed_) {
      auto *group = groupOf(pin);
      auto offset = static_cast<unsigned>(pin - group->base);
      auto pad = padBase_ + size_t{pin} * padStride_;
      if (!locked(*group, offset)) {
        write(pad, configured(read(pad), claim.level, claim.activeLow));
      }
    }
    for (const auto &group : groups_) {
      write(status_ + group.index * 4, ~0u);
      write(enable_ + group.index * 4, group.enabled);
    }
  }

private:
  struct Claim {
    base::Event event;
    bool level = false;
    bool activeLow = false;
  };

  uint32_t read(size_t offset) const {
    return *reinterpret_cast<volatile uint32_t *>(registers_ + offset);
  }

  void write(size_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(registers_ + offset) = value;
  }

  Group *groupOf(uint16_t pin) {
    for (auto &group : groups_) {
      if ((pin >= group.base) && (pin < group.base + group.size)) {
        return &group;
      }
    }
    return nullptr;
  }

  // Zero in a pad's ownership field is the host's; the other values are the security engine's and
  // other agents'.
  bool ownedByHost(const Group &group, unsigned offset) const {
    if (wideOwnership_) {
      return !(read(ownership_ + size_t{group.base + offset} * 4) & 7);
    }
    auto at = ownership_ + (group.ownershipIndex + offset / 8) * 4;
    return !(read(at) & (0xfu << ((offset % 8) * 4)));
  }

  // Each group has a configuration lock register and a transmit lock register beside it.
  bool locked(const Group &group, unsigned offset) const {
    return (read(lock_ + group.index * 8) & (1u << offset)) != 0;
  }

  void mask(Group &group, unsigned offset) {
    group.enabled &= ~(1u << offset);
    write(enable_ + group.index * 4, group.enabled);
  }

  // Linux's order: the status cleared before the enable is set, so a stale edge does not interrupt.
  void unmask(Group &group, unsigned offset) {
    write(status_ + group.index * 4, 1u << offset);
    group.enabled |= 1u << offset;
    write(enable_ + group.index * 4, group.enabled);
  }

  std::string name_;
  base::Pageset pages_;
  base::Vmar mapping_;
  volatile uint8_t *registers_ = nullptr;
  size_t size_ = 0;
  uint32_t revision_ = 0;
  size_t padBase_ = 0;
  size_t padStride_ = 8;
  bool wideOwnership_ = false;
  size_t ownership_ = 0;
  size_t lock_ = 0;
  size_t hostOwnership_ = 0;
  size_t status_ = 0;
  size_t enable_ = 0;
  std::vector<Group> groups_;
  uint16_t pins_ = 0;
  std::map<uint16_t, Claim> claimed_;
};

// One wired line and every community that raises it.
class Line {
public:
  Line(base::Executor &executor, uint32_t number, base::Interrupt interrupt)
      : executor_(executor), number_(number), interrupt_(std::move(interrupt)) {}

  uint32_t number() const { return number_; }

  void add(Community &community) {
    communities_.push_back(&community);
    if (communities_.size() == 1) {
      executor_.spawn(pump());
    }
  }

private:
  bool service() {
    auto found = false;
    for (auto *community : communities_) {
      found = community->service() || found;
    }
    return found;
  }

  // The communities' status registers are the source and the work together: holding a pin and
  // clearing its status quiets it before the line is acknowledged, and they are read again after
  // for a pin that fired between. See "Acknowledging" in drivers/README.md.
  base::Task pump() {
    for (;;) {
      auto raised = co_await base::Awaitable(executor_, interrupt_.handle());
      if (raised != SystemCallError::kSuccess) {
        base::logError("GPIO interrupt %u failed with %ld.", number_, static_cast<long>(raised));
        co_return;
      }

      service();
      interrupt_.acknowledge();
      while (service()) {
      }
    }
  }

  base::Executor &executor_;
  uint32_t number_;
  base::Interrupt interrupt_;
  std::vector<Community *> communities_;
};

class GpioService : public rpc::Gpio::Service {
public:
  explicit GpioService(Community &community) : community_(community) {}

  base::rpc::Handled claim(ClaimContext context) override {
    auto pin = context.params().getPin();
    auto pair = base::EventRef::create();
    auto claimed = community_.claim(pin, context.params().getLevel(),
                                    context.params().getActiveLow(), std::move(pair.first));
    if (claimed != SystemCallError::kSuccess) {
      context.fail(claimed);
      co_return;
    }

    base::logInfo("%s's pin %u is an interrupt, %s, active %s.", community_.name().c_str(), pin,
                  context.params().getLevel() ? "level-triggered" : "edge-triggered",
                  context.params().getActiveLow() ? "low" : "high");
    context.handles.event = std::move(pair.second);
    context.reply();
    co_return;
  }

  base::rpc::Handled acknowledge(AcknowledgeContext context) override {
    if (!community_.acknowledge(context.params().getPin())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    bool high = false;
    auto status = community_.level(context.params().getPin(), high);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setLevel(high);
    context.reply();
    co_return;
  }

private:
  Community &community_;
};

class Callers : public rpc::DeviceProvider::Service {
public:
  Callers(base::Executor &executor, Community &community)
      : executor_(executor), community_(community), service_(community) {}

  base::rpc::Handled suspend(SuspendContext context) override {
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    community_.resume();
    context.reply();
    co_return;
  }

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::Gpio::Server>(executor_, context.paramHandles.client.take(),
                                                      service_);
    server->start();
    servers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Community &community_;
  GpioService service_;
  std::vector<std::unique_ptr<rpc::Gpio::Server>> servers_;
};

class IntelGpio : public rpc::DriverProvider::Service {
public:
  explicit IntelGpio(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel manager = context.paramHandles.manager.take();
    base::Interrupt interrupt = context.paramHandles.interrupt.take();
    auto community =
        std::make_unique<Community>(name, base::Pageset(context.paramHandles.registers.release()));

    // A line this process holds through another community comes with its number and no handle.
    auto number = description.getInterruptNumber();
    auto owned = interrupt.valid();
    Line *line = nullptr;
    if (owned) {
      lines_.push_back(std::make_unique<Line>(executor_, number, std::move(interrupt)));
      line = lines_.back().get();
    } else {
      for (auto &held : lines_) {
        if (number && (held->number() == number)) {
          line = held.get();
        }
      }
    }
    if (!line) {
      base::logError("Declining %s: it arrived without its interrupt.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto properties = co_await describe(name);
    std::string reason;
    auto attached = false;
    try {
      attached = properties &&
                 community->attach(description, properties->first, properties->second, reason);
      if (!properties) {
        reason = "the ACPI service did not describe it";
      }
    } catch (const std::exception &thrown) {
      reason = thrown.what();
    }
    if (!attached) {
      if (owned) {
        lines_.pop_back();
      }
      base::logError("Declining %s: %s.", name.c_str(), reason.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    std::string groups;
    for (const auto &group : community->groups()) {
      groups += (groups.empty() ? "" : ", ") + group.name;
    }
    base::logInfo("Took %s: Intel GPIO community, revision %x, %u pins in %s, interrupt %u%s.",
                  name.c_str(), community->revision(), community->pins(), groups.c_str(), number,
                  owned ? "" : ", shared");

    line->add(*community);
    auto held = std::make_unique<Held>(executor_, std::move(community));
    auto pair = base::Channel::create();
    held->provider = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first),
                                                                   held->callers);
    held->provider->start();
    held_.push_back(std::move(held));
    context.handles.provider = std::move(pair.second);
    context.reply();
    co_return;
  }

private:
  struct Held {
    Held(base::Executor &executor, std::unique_ptr<Community> taken)
        : community(std::move(taken)), callers(executor, *community) {}

    std::unique_ptr<Community> community;
    Callers callers;
    std::unique_ptr<rpc::DeviceProvider::Server> provider;
  };

  // The community's _DSD and each pad group's properties, or nullopt without the ACPI service.
  base::Async<
      std::optional<std::pair<drivers::DeviceProperties, std::vector<drivers::DeviceProperties>>>>
  describe(const std::string &name) {
    if (!firmware_) {
      auto channel = co_await drivers::openFirmware(executor_);
      if (!channel.valid()) {
        co_return std::nullopt;
      }
      firmwareTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(channel),
                                                               rpc::Acpi::kInterfaceId);
      firmware_ = std::make_unique<rpc::Acpi::Client>(*firmwareTransport_);
      firmwareTransport_->start();
    }

    auto properties = co_await drivers::readProperties(*firmware_, name);
    std::vector<drivers::DeviceProperties> children;
    for (const auto &[child, path] : properties.children) {
      children.push_back(co_await drivers::readProperties(*firmware_, path));
    }
    co_return std::make_pair(std::move(properties), std::move(children));
  }

  base::Executor &executor_;
  std::unique_ptr<base::rpc::Client> firmwareTransport_;
  std::unique_ptr<rpc::Acpi::Client> firmware_;
  std::vector<std::unique_ptr<Line>> lines_;
  std::vector<std::unique_ptr<Held>> held_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, IntelGpio &driver) : executor_(executor), driver_(driver) {}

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
  IntelGpio &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::intel_gpio

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Not started: no executor.");
    return 1;
  }

  desktop::intel_gpio::IntelGpio driver(executor);
  desktop::intel_gpio::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
