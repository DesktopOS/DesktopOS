/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Device manager
 *   Desktop Device Manager
 **********************************************************/
#include "../loader/manifest.h"

#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/suspendprobe.h>
#include <base/system.h>
#include <base/system/debug.h>
#include <base/timer.h>
#include <base/trace.h>
#include <base/vfs.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <desktop/boot_archive.h>
#include <desktop/device_table.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <map>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
constexpr size_t kPageSize = 0x1000;

// The upper bound for every device DMA pool. See the allocation for why it is not all of memory;
// kernel/memory/init.cpp splits its regions here for the same reason, so this bound selects a
// region rather than requiring a search.
constexpr uintptr_t kDmaAddressLimit = 0x100000000;

// Where manifests are, in the archive and on the installed volume, which is also where drivers
// declare the devices they drive. Read here for the keys the Loader ignores: the archive's at
// startup, and the volume's at rescan for drivers the archive does not carry.
constexpr std::string_view kManifestDirectory = "/Desktop/Manifests";

// Where the archive's programs are, which determines whether a driver can start before the system
// volume is mounted.
constexpr std::string_view kServicesDirectory = "/Desktop/Services";

// The `devices` scopes that name calls rather than a device class: rescan, and prepareToStop and
// suspend, which act on every device. See CallerRegistry.
constexpr std::string_view kRescanScope = "rescan";
constexpr std::string_view kSuspendScope = "suspend";

bool isControlScope(std::string_view scope) {
  return (scope == kRescanScope) || (scope == kSuspendScope);
}

// A read-only mapped blob. Both inputs arrive this way: there is no file system yet, and both are
// pagesets the kernel provides.
struct Mapping {
  desktop::base::Pageset pageset;
  desktop::base::Vmar vmar;
  const void *base = nullptr;
  size_t size = 0;
};

Mapping mapRead(desktop::base::Pageset pageset) {
  Mapping mapping;
  auto extent = pageset.size();

  mapping.vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
  mapping.base = reinterpret_cast<const void *>(
      mapping.vmar.map(pageset, extent, desktop::MemoryPermissions::kRead,
                       desktop::MemoryCache::kWriteBack, 0, mapping.vmar.start()));
  mapping.size = extent;
  mapping.pageset = std::move(pageset);
  return mapping;
}

// One driver, as its manifest declares it.
struct Driver {
  std::string service;
  std::string program;
  std::string deviceClass;
  std::vector<std::string> identifiers;

  // The classes a device this driver binds may also present; see DriverProvider.bind.
  std::vector<std::string> presents;

  // Whether the boot archive contains this driver's program. This alone decides which drivers the
  // boot pass may offer devices to, since the Loader has nowhere to read other drivers from before
  // the system volume is mounted. Archive membership is the policy, so there is no second place for
  // it to disagree.
  bool inArchive = false;

  // Whether this driver may publish devices on its bus. Declared like every other capability, since
  // publishing decides which physical addresses get mapped into pagesets for other programs.
  bool bus = false;
  size_t dmaSize = desktop::loader::Declaration::kDefaultDmaSize;

  // Created the first time a device is offered to this driver and kept: one channel serves every
  // device it takes, and reopening the name would start a second connection to a program already
  // running. Dropped when the program ends, so the next offer opens the name again, which starts it
  // again. See Manager::driverEnded.
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::DriverProvider::Client> provider;

  // How many times the name was opened, so a watcher of an earlier connection knows it was
  // replaced.
  uint64_t opened = 0;

  // Which of those connections last closed because the program ended.
  uint64_t ended = 0;

  // Held from opening the driver's name through the answer to one bind, so a driver is offered one
  // device at a time while other drivers are offered theirs. Waiters take it in the order they
  // arrive. Held indirectly, since the list of drivers can move.
  std::unique_ptr<desktop::base::AsyncMutex> binding;

  bool mayPresent(std::string_view presented) const {
    return std::find(presents.begin(), presents.end(), presented) != presents.end();
  }

  bool claims(std::string_view identifier) const {
    for (const auto &claimed : identifiers) {
      if (claimed == identifier) {
        return true;
      }
    }

    return false;
  }
};

// One more class a device presents, under a name of its own.
struct Presented {
  std::string name;
  std::string deviceClass;
};

// One device waiting to be matched.
//
// The kernel's table and bus drivers' children share one list and one matching rule, which is the
// point of publishing: a driver cannot tell where its device came from.
struct Pending {
  uint64_t id = 0;
  uint64_t publisher = 0;
  uint32_t node = desktop::DeviceTable::kNoNode;
  std::string name;
  std::vector<std::string> identifiers;
  std::vector<desktop::DeviceRegister> registers;
  std::vector<desktop::DevicePort> ports;
  desktop::FramebufferLayout framebuffer{};
  uint32_t interruptNumber = 0;
  uint32_t interruptFlags = 0;
  bool hasInterrupt = false;

  // The lines after that one, which its driver asks for (DeviceManager.interrupt).
  std::vector<desktop::DeviceInterrupt> moreInterrupts;
  uint32_t messageRequester = 0xffffffffu;
  uint16_t pciSegment = 0;
  uint8_t pciStartBus = 0;

  // The isolation group its bus put it in, zero for none; see reportGroups.
  uint32_t isolationGroup = 0;

  // A device its bus published before it that it depends on, or zero: it starts once its supplier
  // has, resumes once its supplier has, and suspends before it. See DeviceManager.publish.
  uint64_t supplier = 0;
  std::shared_ptr<desktop::base::Channel> childTransport;

  // The names of the classes its bus serves for it, whatever driver binds it
  // (DeviceManager.publish's `presents`). Listed and opened while it is published and its bus is
  // bound; opening one reaches the bus's provider, which is told this device's identity.
  std::vector<Presented> busPresented;

  // The wired line, claimed on the first offer and held until a driver takes the device, so each
  // driver receives a duplicate. A driver that declines replies before its handler returns and
  // closes what it was sent, so a line claimed afresh for the next offer could still be held by the
  // driver that just declined. Shared, since the binding pass works on a copy of this entry.
  std::shared_ptr<desktop::base::Interrupt> line;

  // Which drivers this device has been offered to, and whether one took it. A pass runs twice, once
  // over the archive's drivers and once over all, and each offer costs a register pageset, an
  // interrupt line and a quarter megabyte of contiguous memory whether taken or declined.
  // Remembering past attempts keeps the second pass from repeating the first's work.
  std::vector<size_t> tried;
  bool taken = false;
  bool removed = false;

  // Whether a binding pass is offering it to drivers now. What depends on it waits until it is not.
  bool starting = false;

  // Whether its bus was asked to power it down for having no driver, and whether it did. Asked
  // once, after the rescan, since before then a driver on the installed volume may still take it.
  // See idleUnbound.
  bool idleAsked = false;
  bool idled = false;

  // The kernel's records of the device as drivers that ended drove it, each holding the memory
  // allocated for the device: a driver that ends leaves its device doing whatever it was, which can
  // include writing that memory. Released once the device is known to have been reset, by a driver
  // whose bind says it reset it or by a bus whose wakeChild says waking did, or once the device is
  // removed. Shared, since the binding pass works on a copy of this entry. See
  // drivers/README.md#when-a-driver-ends.
  std::vector<std::shared_ptr<desktop::base::Device>> retired;

  bool wasOffered(size_t driver) const {
    for (auto which : tried) {
      if (which == driver) {
        return true;
      }
    }

    return false;
  }
};

// One device a driver took, and the channel callers reach it through.
struct Bound {
  uint64_t deviceId = 0;
  std::string name;

  // Empty for a part of another device, whose name is the firmware's and only for the log. See
  // DriverProvider.bind.
  std::string deviceClass;

  // The names of the other classes its driver said it presents, which reach the same provider.
  // They are the device's, so they are listed, opened and withdrawn with it.
  std::vector<Presented> presented;

  // The service name of the driver that took it. Everything else about the device is in the queue
  // entry deviceId names, so this is the only new fact binding produces.
  std::string driver;
  bool active = true;
  bool accepting = true;

  // The channel callers reach the device through, owned by its client.
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::DeviceProvider::Client> connect;

  // A duplicate of the kernel's record of the device that its driver was given, which keeps the
  // memory allocated for the device in place if the driver ends without stopping the device. See
  // Pending::retired.
  desktop::base::Device access;

  // For a bus, whether it has reported publishing everything, shared with its DeviceChannel. Set
  // for a bus whose driver ends first; see Manager::stopEnumerating.
  std::shared_ptr<bool> enumerated;

  // Whether the device can reach memory, being a PCI function or given a DMA pool, and whether an
  // IOMMU confines what it reaches. reportUnconfined names those that can and are not, once.
  bool reachesMemory = false;
  bool translated = false;
  bool reported = false;
};
// One span in the `device` trace category, over one device's start, suspend or resume, named for
// the work and the device. Asynchronous, since the devices' spans overlap on the manager's one
// thread. See library/trace.md.
class DeviceSpan {
public:
  DeviceSpan(const char *work, const std::string &device) {
    if (desktop::base::traceEnabled(desktop::TraceCategory::kDevice)) {
      name_ = std::string(work) + " " + device;
      span_ = desktop::base::traceAsyncBegin(desktop::TraceCategory::kDevice, name_.c_str());
    }
  }

  ~DeviceSpan() {
    if (span_) {
      desktop::base::traceAsyncEnd(desktop::TraceCategory::kDevice, name_.c_str(), span_);
    }
  }

  DeviceSpan(const DeviceSpan &) = delete;
  DeviceSpan &operator=(const DeviceSpan &) = delete;

private:
  std::string name_;
  uint64_t span_ = 0;
};
} // namespace

class Manager;

// One driver's connection about one device.
//
// Publishing is refused unless the driver's manifest declares it a bus, since what a bus publishes
// decides which physical addresses this manager maps into pagesets for others.
//
// Declared here and defined after Manager, since it is held by one and calls the other.
class DeviceChannel : public desktop::rpc::DeviceManager::Service {
public:
  // Keeps the entry's facts, not the handles it shares with the queue: those must go when the
  // queue's entry lets them go, however long the driver keeps this channel open. Retired records
  // held here would keep an ended driver's memory mapped after the device was reset.
  DeviceChannel(Manager &manager, Pending device, bool bus, uint64_t publisher,
                std::vector<std::string> presents)
      : manager_(manager), device_(std::move(device)), bus_(bus), publisher_(publisher),
        presents_(std::move(presents)) {
    device_.retired.clear();
    device_.line.reset();
    device_.childTransport.reset();
  }

  desktop::base::rpc::Handled publish(PublishContext context) override;
  desktop::base::rpc::Handled enumerated(EnumeratedContext context) override;

  // Set once a bus reports it has published everything; see Bound::enumerated.
  const std::shared_ptr<bool> &enumeratedFlag() const { return enumerated_; }
  desktop::base::rpc::Handled region(RegionContext context) override;
  desktop::base::rpc::Handled interrupt(InterruptContext context) override;
  desktop::base::rpc::Handled remove(RemoveContext context) override;

private:
  // Whether a PCI requester is on a bus this channel's device decodes the configuration space of.
  bool namesOwnFunction(uint32_t requester) const {
    constexpr unsigned kBusShift = 20;
    auto segment = requester >> 16;
    auto bus = (requester >> 8) & 0xff;
    if (device_.registers.empty() || (segment != device_.pciSegment) ||
        (bus < device_.pciStartBus)) {
      return false;
    }

    return (uint64_t{bus - device_.pciStartBus + 1} << kBusShift) <= device_.registers[0].size;
  }

  Manager &manager_;
  Pending device_;
  bool bus_;
  uint64_t publisher_;

  // The classes the bus's manifest presents, which it may present for the devices it publishes.
  std::vector<std::string> presents_;
  std::shared_ptr<bool> enumerated_ = std::make_shared<bool>(false);
};

// The manager's end of one driver's connection about one device.
//
// Created per bind, so the channel identifies the device: region needs no index and publish needs
// no bus identifier. Most are declined (the virt board has 32 identical MMIO slots, and every
// virtio driver is offered all of them), so cleaning up unwanted connections matters. See
// Manager::collect.
//
// Members are destroyed in reverse declaration order: the server, which owns the channel, calls the
// object, so it must be destroyed first.
struct Conversation {
  std::unique_ptr<DeviceChannel> device;
  std::unique_ptr<desktop::rpc::DeviceManager::Server> server;
};

// Matches devices the kernel found against drivers the archive declares, hands each device to the
// driver that claims it, and serves the bound devices.
class Manager : public desktop::rpc::DeviceRegistry::Service {
public:
  // Defined out of line, since members below use a type that is incomplete here.
  ~Manager();

  Manager(desktop::base::Executor &executor, desktop::SystemHandle system,
          desktop::base::Channel registry)
      : executor_(executor), bindingLock_(executor), bindingChanged_(executor), system_(system),
        registryTransport_(executor, std::move(registry),
                           desktop::rpc::ServiceRegistry::kInterfaceId),
        registry_(registryTransport_) {
    registryTransport_.start();
  }

  // Every driver manifest in the archive. A manifest that fails to parse is reported and skipped,
  // so one bad file costs only the devices it would have driven.
  void readManifests(const desktop::BootArchive &archive) {
    for (const auto &payload : archive.filesIn(kManifestDirectory)) {
      if (!isManifest(payload.name)) {
        continue;
      }

      auto driver =
          parseDriver({static_cast<const char *>(payload.data), payload.size}, payload.path);
      if (driver) {
        desktop::BootArchive::File image;
        driver->inArchive = archive.findIn(kServicesDirectory, driver->program, image);
        addDriver(std::move(*driver));
      }
    }
  }

  // The manifests of drivers the archive does not declare, read from the installed volume. As
  // trustworthy as the archive's: /Desktop is sealed, and the Loader has already required every
  // declaration the archive shares with it to match. Called by rescan, since the volume is mounted
  // by then. Returns how many drivers were added.
  //
  // Read with this executor's own calls rather than the C library's blocking ones, so the manager
  // keeps answering while the file system works.
  desktop::base::Async<size_t> readInstalledManifests() {
    desktop::base::Channel root;
    uint64_t device = 0;
    auto error = desktop::vfs::openRoot(root, device);
    if (error != desktop::SystemCallError::kSuccess) {
      desktop::base::logWarning("Could not reach the namespace to read installed drivers: %ld.",
                                static_cast<long>(error));
      co_return 0;
    }

    desktop::base::rpc::Client rootTransport(executor_, std::move(root),
                                             desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client rootDirectory(rootTransport);
    rootTransport.start();
    auto opened =
        co_await desktop::vfs::openPath(executor_, rootDirectory, kManifestDirectory, device);
    rootTransport.stop();
    if (!opened.ok() || !opened.directory.valid()) {
      desktop::base::logWarning("Could not open the installed %.*s: %ld.",
                                static_cast<int>(kManifestDirectory.size()),
                                kManifestDirectory.data(), static_cast<long>(opened.status));
      co_return 0;
    }

    desktop::base::rpc::Client transport(executor_, std::move(opened.directory),
                                         desktop::rpc::Directory::kInterfaceId);
    desktop::rpc::Directory::Client directory(transport);
    transport.start();

    std::vector<std::string> names;
    for (uint32_t cursor = 0;;) {
      auto request = directory.listRequest();
      request.setCursor(cursor);
      auto listed = co_await request.send();
      if (!listed.ok()) {
        desktop::base::logWarning("Listing the installed manifests failed with %ld.",
                                  static_cast<long>(listed.status()));
        break;
      }

      for (auto entry : listed.results().getEntries()) {
        std::string name = entry.getName().cStr();
        if ((entry.getKind() != ::Kind::DIRECTORY) && isManifest(name)) {
          names.push_back(std::move(name));
        }
      }

      if (!listed.results().getMore()) {
        break;
      }
      cursor = listed.results().getNext();
    }

    std::vector<Driver> found;
    for (const auto &name : names) {
      auto path = std::string(kManifestDirectory) + "/" + name;
      auto request = directory.openRequest();
      request.setName(name);
      auto file = co_await request.send();
      if (!file.ok()) {
        desktop::base::logWarning("Opening %s failed with %ld.", path.c_str(),
                                  static_cast<long>(file.status()));
        continue;
      }

      desktop::base::Channel fileChannel = file.handles.file.take();
      desktop::base::rpc::Client fileTransport(executor_, std::move(fileChannel),
                                               desktop::rpc::File::kInterfaceId);
      desktop::rpc::File::Client reader(fileTransport);
      fileTransport.start();
      auto placed = co_await reader.mapRequest().send();
      fileTransport.stop();
      if (!placed.ok()) {
        desktop::base::logWarning("Mapping %s failed with %ld.", path.c_str(),
                                  static_cast<long>(placed.status()));
        continue;
      }

      auto offset = static_cast<size_t>(placed.results().getOffset());
      auto size = static_cast<size_t>(placed.results().getSize());
      auto mapping = mapRead(desktop::base::Pageset(placed.handles.pages.release()));
      auto driver = parseDriver({static_cast<const char *>(mapping.base) + offset, size}, path);
      if (driver) {
        found.push_back(std::move(*driver));
      }
    }

    transport.stop();

    // Under the binding lock, since a binding pass holds a driver across its awaits and appending
    // can move the list.
    auto held = co_await bindingLock_.lock();
    size_t added = 0;
    for (auto &driver : found) {
      added += addDriver(std::move(driver));
    }

    co_return added;
  }

  static bool isManifest(std::string_view name) {
    return (name.size() > 5) && (name.substr(name.size() - 5) == ".json");
  }

  // The driver a manifest declares, or nothing for a service that is not a driver or a manifest
  // that fails to parse, which is reported and skipped so one bad file costs only the devices it
  // would have driven.
  static std::optional<Driver> parseDriver(std::string_view text, std::string_view path) {
    desktop::loader::Declaration declaration;
    std::string error;
    if (!desktop::loader::parseManifest(text, declaration, error)) {
      desktop::base::logError("%.*s is not a manifest: %s.", static_cast<int>(path.size()),
                              path.data(), error.c_str());
      return std::nullopt;
    }

    // Every service has a manifest and most are not drivers. A driver is one that claims devices,
    // the key the Loader ignores.
    if (declaration.devices.empty()) {
      return std::nullopt;
    }

    // A caller's `devices` scopes name the classes it may open and the two calls only some
    // programs may make, so a class may not share a name with either.
    if (isControlScope(declaration.deviceClass)) {
      desktop::base::logError("%.*s declares the class %s, which is reserved.",
                              static_cast<int>(path.size()), path.data(),
                              declaration.deviceClass.c_str());
      return std::nullopt;
    }
    for (const auto &presented : declaration.presents) {
      if (isControlScope(presented)) {
        desktop::base::logError("%.*s presents the class %s, which is reserved.",
                                static_cast<int>(path.size()), path.data(), presented.c_str());
        return std::nullopt;
      }
    }

    Driver driver;
    driver.service = declaration.services.front();
    driver.program = declaration.program;
    driver.deviceClass = declaration.deviceClass;
    driver.presents = std::move(declaration.presents);
    driver.bus = declaration.bus;
    driver.dmaSize = declaration.dmaSize;
    driver.identifiers = std::move(declaration.devices);
    return driver;
  }

  // Adds a driver unless one with the same program is known, which is the case for every archive
  // driver when the installed manifests are read. Returns whether it was added.
  bool addDriver(Driver driver) {
    if (std::any_of(drivers_.begin(), drivers_.end(),
                    [&](const auto &known) { return known.program == driver.program; })) {
      return false;
    }

    // Built as one string so the line reaches the Logger intact.
    std::string drives;
    for (const auto &identifier : driver.identifiers) {
      drives += ' ';
      drives += identifier;
    }

    desktop::base::logInfo("%s drives%s as %s%s, %s.", driver.service.c_str(), drives.c_str(),
                           driver.deviceClass.c_str(), driver.bus ? ", and drives a bus" : "",
                           driver.inArchive ? "out of the boot archive" : "off the system volume");
    driver.binding = std::make_unique<desktop::base::AsyncMutex>(executor_);
    drivers_.push_back(std::move(driver));
    return true;
  }

  // Everything the kernel found, as the work list matching walks.
  void enqueue(const desktop::DeviceTable &table) {
    for (auto device : table) {
      Pending pending;
      pending.node = device.index;
      pending.framebuffer = device.framebuffer;
      pending.name = std::string(device.name);

      for (auto identifier : device.identifiers) {
        pending.identifiers.emplace_back(identifier);
      }

      for (uint32_t i = 0; i < device.registerCount; ++i) {
        pending.registers.push_back(device.registers[i]);
      }

      for (uint32_t i = 0; i < device.portCount; ++i) {
        pending.ports.push_back(device.ports[i]);
      }

      if (device.interruptCount) {
        pending.hasInterrupt = true;
        pending.interruptNumber = device.interrupts[0].number;
        pending.interruptFlags = device.interrupts[0].flags;
        pending.moreInterrupts.assign(device.interrupts + 1,
                                      device.interrupts + device.interruptCount);
      }

      pending.id = nextDeviceId_++;
      queue_.push_back(std::move(pending));
    }
  }

  // Devices no hardware describes, named by the boot command line's software= option, such as
  // software=wirelesssim. Each is offered as software:<name>, with no registers, interrupt or
  // ports, to whichever driver claims that identifier. See drivers/README.md.
  void enqueueSoftware(std::string_view names) {
    while (!names.empty()) {
      auto comma = names.find(',');
      auto name = names.substr(0, comma);
      names = comma == std::string_view::npos ? std::string_view() : names.substr(comma + 1);
      if (name.empty()) {
        continue;
      }

      Pending pending;
      pending.name = "software:" + std::string(name);
      pending.identifiers.push_back(pending.name);
      pending.id = nextDeviceId_++;
      queue_.push_back(std::move(pending));
    }
  }

  // One binding pass: what it may offer, and what it has done. Shared by the pass and the starts it
  // spawns, which all end before the pass does.
  struct Pass {
    // Only drivers whose programs are in the boot archive; see Driver::inArchive.
    bool bootOnly = false;

    // Whether the walk is for the firmware framebuffer, which follows everything else so that a
    // display driver takes the display first.
    bool firmware = false;

    size_t bound = 0;
    size_t starting = 0;
  };

  // What one offer of a device to one driver came to.
  enum class Offer {
    kTaken,
    kDeclined,

    // The driver ended before answering, so the offer does not count: it is not recorded as tried,
    // and a later pass offers the device to the driver's program started again.
    kRetry,
  };

  // Offers every device to the drivers that claim it, starting each device as soon as what it
  // depends on has started, alongside the others, and returns how many were bound. bootOnly
  // excludes images unavailable until the system volume mounts. The later pass includes them;
  // Pending::tried prevents repeating earlier allocations and bind attempts.
  //
  // A device depends on the bus that published it and on the supplier its bus named, and waits
  // while either is being started, so the bound list has each after both. A driver is offered one
  // device at a time; see Driver::binding. See drivers/README.md#enumeration-and-matching.
  desktop::base::Async<size_t> bindPass(bool bootOnly) {
    // A rescan and a publication must not offer the same device to different drivers concurrently.
    // Publication handlers remain runnable while this pass awaits its starts or enumeration.
    auto held = co_await bindingLock_.lock();
    Pass pass;
    pass.bootOnly = bootOnly;
    size_t at = 0;

    for (;;) {
      // Indexed and reread, since buses publish into the list while the starts run.
      for (; at < queue_.size(); ++at) {
        auto &device = queue_[at];
        if (device.taken || device.removed || device.starting || !nextDriver(device, pass, {})) {
          continue;
        }

        device.starting = true;
        ++pass.starting;
        executor_.spawn(start(at, pass));
      }

      // Reaching the end of the list does not mean enumeration is complete while a bus is still
      // enumerating. A bus answers its bind before publishing anything, so its children arrive
      // after the walk passed it, and on the PC every disk is one of those children. So wait for
      // the starts and the buses to finish, walking whatever is published meanwhile.
      //
      // This terminates because each device binds once and there are finitely many: a bus behind a
      // bus raises the count again while its parent's children are walked.
      if (!pass.starting && !enumerating_) {
        if (!bootOnly && !pass.firmware) {
          pass.firmware = true;
          at = 0;
          continue;
        }
        break;
      }

      if (!pass.starting) {
        desktop::base::logDebug("Waiting for %zu bus enumeration(s).", enumerating_);
      }
      co_await bindingChanged_;
    }

    flushSpans();
    co_return pass.bound;
  }

  // Writes out the device spans recorded so far. The manager waits idle between passes and
  // suspends, so its records would otherwise wait for a buffer that rarely fills.
  static void flushSpans() {
    if (desktop::base::traceEnabled(desktop::TraceCategory::kDevice)) {
      desktop::base::traceFlush();
    }
  }

  // The next driver to offer `device` in `pass`: of those that claim its identifiers, most specific
  // identifier first, the first it has not been offered and the pass may use. `skipped` are those
  // its start offered without the offer counting, which it does not offer again.
  std::optional<size_t> nextDriver(const Pending &device, const Pass &pass,
                                   const std::vector<size_t> &skipped) const {
    const bool firmware = std::find(device.identifiers.begin(), device.identifiers.end(),
                                    "firmware:framebuffer") != device.identifiers.end();
    if (firmware != pass.firmware) {
      return std::nullopt;
    }
    if (firmware && std::any_of(bound_.begin(), bound_.end(), [](const auto &bound) {
          return bound->active && bound->deviceClass == "display";
        })) {
      return std::nullopt;
    }

    for (const auto &identifier : device.identifiers) {
      for (size_t which = 0; which < drivers_.size(); ++which) {
        const auto &driver = drivers_[which];
        if (!driver.claims(identifier)) {
          continue;
        }

        if (!firmware && driver.deviceClass == "display" &&
            std::any_of(queue_.begin(), queue_.end(), [](const auto &pending) {
              return pending.taken && pending.framebuffer.width;
            })) {
          continue;
        }

        if ((pass.bootOnly && !driver.inArchive) || device.wasOffered(which) ||
            (std::find(skipped.begin(), skipped.end(), which) != skipped.end())) {
          continue;
        }

        return which;
      }
    }

    return std::nullopt;
  }

  // Whether what the device at `at` depends on is being started: the bus that published it, or the
  // supplier its bus named.
  bool dependencyStarting(size_t at) const {
    auto starting = [&](uint64_t id) {
      const auto *entry = pendingOf(id);
      return entry && entry->starting;
    };

    const auto &device = queue_[at];
    auto bus = publishedBy_.find(device.publisher);
    return (device.publisher && (bus != publishedBy_.end()) && starting(bus->second)) ||
           (device.supplier && starting(device.supplier));
  }

  // Starts the device at `at` in `pass`: once what it depends on has started, offers it to each
  // driver that claims it in turn, until one takes it. Its span opens once the first driver is
  // free, so it includes waiting for a later one busy with another device.
  desktop::base::Task start(size_t at, Pass &pass) {
    while (dependencyStarting(at)) {
      co_await bindingChanged_;
    }

    std::optional<DeviceSpan> span;
    std::vector<size_t> skipped;
    for (;;) {
      if (queue_[at].taken || queue_[at].removed) {
        break;
      }

      auto which = nextDriver(queue_[at], pass, skipped);
      if (!which) {
        break;
      }

      auto held = co_await drivers_[*which].binding->lock();
      if (!span) {
        span.emplace("start", queue_[at].name);
      }

      auto offered = co_await offer(at, *which);
      if (offered == Offer::kTaken) {
        ++pass.bound;
        break;
      }
      if (offered == Offer::kRetry) {
        skipped.push_back(*which);
      }
    }

    span.reset();
    queue_[at].starting = false;
    --pass.starting;
    bindingChanged_.notify();
    co_return;
  }

  // Whether the driver `service` took a device, still bound, whose wired line is `number`: the
  // line is then its process's already.
  bool holdsLine(const std::string &service, uint32_t number) const {
    for (const auto &bound : bound_) {
      if (!bound->active || (bound->driver != service)) {
        continue;
      }
      for (const auto &pending : queue_) {
        if ((pending.id == bound->deviceId) && !pending.removed && pending.hasInterrupt &&
            (pending.interruptNumber == number)) {
          return true;
        }
      }
    }
    return false;
  }

  // Offers the device at `at` to driver `which`, with that driver's binding lock held.
  desktop::base::Async<Offer> offer(size_t at, size_t which) {
    // Copied, since publishing during the awaits below can reallocate the list. Drivers are added
    // only under the binding lock, which the pass holds, so the reference stays good.
    auto device = queue_[at];
    auto &driver = drivers_[which];

    // Its bus powered it down for having no driver; a driver installed since gets it as
    // the bus found it. Waking it may reset it, which stops what an ended driver left it
    // doing.
    if (queue_[at].idled) {
      queue_[at].idled = false;
      if (co_await wakeOnBus(device)) {
        releaseRetired(at, device, "its bus reset it waking it");
      }
    }

    device.tried.push_back(which);
    queue_[at].tried.push_back(which);

    // Opened once per driver, not per device. The Loader starts the program if it is not
    // running, which is how drivers are started.
    if (!driver.provider) {
      auto request = registry_.openRequest();
      request.setName(driver.service);

      auto response = co_await request.send();
      if (!response.ok()) {
        desktop::base::logError("Opening %s failed with %ld.", driver.service.c_str(),
                                static_cast<long>(response.status()));
        co_return Offer::kDeclined;
      }

      driver.transport = std::make_unique<desktop::base::rpc::Client>(
          executor_, response.handles.service.take(), desktop::rpc::DriverProvider::kInterfaceId);
      driver.provider = std::make_unique<desktop::rpc::DriverProvider::Client>(*driver.transport);
      driver.transport->start();
      executor_.spawn(watchDriver(which, ++driver.opened));
    }

    // Everything the driver will receive is prepared before contacting it. A device whose
    // registers or interrupt cannot be created cannot be offered, and is reported against
    // the device rather than looking like a driver refusal.
    desktop::base::Pageset registers;
    desktop::base::Interrupt line;
    desktop::base::Device kernelDevice;
    desktop::base::Device access;
    bool translated = false;
    desktop::base::Pageset dma;
    desktop::base::Channel manager;
    desktop::base::Channel childTransport;
    uint64_t offset = 0;
    uint64_t dmaAddress = 0;
    bool lineless = false;

    try {
      // A pageset starts on a page boundary but a device need not. The virt board packs
      // eight virtio-mmio transports into one page, so seven of every eight start partway
      // through, and a driver given a pageset without an offset would read the registers of
      // another transport on the same page.
      if (!device.registers.empty() && device.registers[0].size) {
        auto address = device.registers[0].address;
        auto page = address & ~uint64_t{kPageSize - 1};
        offset = address - page;
        registers = desktop::base::PagesetRef::createPhysical(
            system_, static_cast<uintptr_t>(page),
            static_cast<size_t>(offset + device.registers[0].size));
      }

      // A wired line is one process's. A driver that took another device on the line already holds
      // it, so this one is offered with the line's number and no handle, and the driver serves
      // both from the line it has, as the XPS 13's five GPIO communities share one. A line another
      // driver holds is not given at all: the device is offered without it, and its driver polls or
      // declines. See drivers/README.md#wired-lines.
      if (device.hasInterrupt && !device.line) {
        if (!holdsLine(driver.service, device.interruptNumber)) {
          try {
            device.line =
                std::make_shared<desktop::base::Interrupt>(desktop::base::InterruptRef::create(
                    system_, device.interruptNumber, device.interruptFlags));
            queue_[at].line = device.line;
          } catch (const desktop::AlreadyExistsException &) {
            lineless = true;
            desktop::base::logWarning("%s is offered to %s without its interrupt %u, which "
                                      "another driver holds.",
                                      device.name.c_str(), driver.service.c_str(),
                                      device.interruptNumber);
          }
        }
      }
      if (device.line) {
        line = device.line->duplicate(desktop::InterruptRights::kAll);
      }

      kernelDevice = createDevice(device);
      access = kernelDevice.duplicate(desktop::DeviceRights::kObserve);
      translated = (kernelDevice.info().device.flags & desktop::kDeviceTranslated) != 0;

      if (driver.dmaSize) {
        // Below 4 GB, because a device limited to 32-bit addressing cannot use a pool
        // above it, and nothing here knows which devices those are: a controller's
        // addressing width is read from its registers later, by a driver that already has
        // the memory. A pool is at most 4 MB and there are only a few, so bounding all of
        // them is cheaper than a single truncated transfer.
        //
        // Falls back to unbounded if that fails, for a board with all its RAM above 4 GB.
        // A driver that cannot address its pool then refuses to bind and reports why.
        try {
          dma = kernelDevice.allocateContiguous(driver.dmaSize, kDmaAddressLimit, dmaAddress);
        } catch (const std::exception &) {
          dma = kernelDevice.allocateContiguous(driver.dmaSize, 0, dmaAddress);
        }
      }

      if (device.childTransport) {
        childTransport = device.childTransport->duplicate(desktop::ChannelRights::kAll);
      }
    } catch (const std::exception &thrown) {
      desktop::base::logError("%s could not be prepared: %s.", device.name.c_str(), thrown.what());
      co_return Offer::kDeclined;
    }

    // Every driver gets one: it is how a device with multiple register windows, such as any
    // PCI function, reaches the others. Only a declared bus may publish on it, which the
    // channel enforces.
    manager = openDeviceChannel(device, driver.bus, driver.presents);
    auto enumerated = conversations_.back()->device->enumeratedFlag();

    auto request = driver.provider->bindRequest();
    auto description = request.initDevice();
    description.setNode(device.node);
    description.setName(capnp::Text::Reader(device.name.data(), device.name.size()));

    auto framebuffer = description.initFramebuffer();
    framebuffer.setWidth(device.framebuffer.width);
    framebuffer.setHeight(device.framebuffer.height);
    framebuffer.setStride(device.framebuffer.stride);
    framebuffer.setBytesPerPixel(device.framebuffer.bytesPerPixel);
    framebuffer.setRedMask(device.framebuffer.redMask);
    framebuffer.setGreenMask(device.framebuffer.greenMask);
    framebuffer.setBlueMask(device.framebuffer.blueMask);
    framebuffer.setReservedMask(device.framebuffer.reservedMask);

    auto names = description.initIdentifiers(static_cast<unsigned>(device.identifiers.size()));
    for (unsigned i = 0; i < device.identifiers.size(); ++i) {
      names.set(i, capnp::Text::Reader(device.identifiers[i].data(), device.identifiers[i].size()));
    }

    if (!device.registers.empty()) {
      description.setRegisterAddress(device.registers[0].address);
      description.setRegisterSize(device.registers[0].size);
    }

    auto describedRegisters =
        description.initRegisters(static_cast<unsigned>(device.registers.size()));
    for (unsigned i = 0; i < device.registers.size(); ++i) {
      describedRegisters[i].setAddress(device.registers[i].address);
      describedRegisters[i].setSize(device.registers[i].size);
      describedRegisters[i].setBusAddress(device.registers[i].busAddress);
    }

    auto describedPorts = description.initPorts(static_cast<unsigned>(device.ports.size()));
    for (unsigned i = 0; i < device.ports.size(); ++i) {
      describedPorts[i].setBase(device.ports[i].base);
      describedPorts[i].setCount(device.ports[i].count);
    }

    description.setRegisterOffset(offset);
    description.setInterruptNumber((device.hasInterrupt && !lineless) ? device.interruptNumber : 0);
    description.setDmaAddress(dmaAddress);
    description.setDmaSize(driver.dmaSize);
    description.setPciSegment(device.pciSegment);
    description.setPciStartBus(device.pciStartBus);

    request.handles.registers = std::move(registers);
    request.handles.interrupt = std::move(line);
    request.handles.dma = std::move(dma);
    request.handles.manager = std::move(manager);
    request.handles.transport = std::move(childTransport);
    request.handles.access = std::move(kernelDevice);

    // Count before the request: a driver may report enumeration complete before this
    // coroutine resumes from its successful bind response.
    if (driver.bus) {
      ++enumerating_;
    }

    // Before binding a display driver, since the kernel has been drawing diagnostics into
    // the firmware framebuffer since boot and the two must not share a scanout. This is the
    // only place that knows the display is changing hands. A panic still draws; see
    // common-include/base/system/debug.h.
    if (driver.deviceClass == "display") {
      desktop::base::debugConsoleRelease();
    }

    desktop::base::logDebug("Binding %s to %s.", driver.service.c_str(), device.name.c_str());
    auto response = co_await request.send();
    if (!response.ok()) {
      if (driver.bus) {
        busFinished();
      }

      // A driver that ended while this was offered never answered it, so the offer does not
      // count: its program started again is offered the device too. See driverEnded.
      if ((response.status() == desktop::SystemCallError::kPeerClosed) ||
          (response.status() == desktop::SystemCallError::kCanceled)) {
        std::erase(queue_[at].tried, which);
        co_return Offer::kRetry;
      }

      // Declining is normal, not a failure: every virtio-mmio transport on the virt board
      // has the same compatible string, and most slots are empty.
      if (response.status() != desktop::SystemCallError::kNotFound) {
        desktop::base::logDebug("%s declined %s: %ld.", driver.service.c_str(), device.name.c_str(),
                                static_cast<long>(response.status()));
      }

      co_return Offer::kDeclined;
    }

    auto bound = std::make_unique<Bound>();
    bound->deviceId = device.id;
    auto part = response.results().getPart();
    bound->deviceClass = part ? "" : driver.deviceClass;
    bound->driver = driver.service;
    bound->access = std::move(access);
    bound->reachesMemory =
        (device.messageRequester != desktop::kNoRequester) || (driver.dmaSize != 0);
    bound->translated = translated;
    if (driver.bus) {
      bound->enumerated = std::move(enumerated);
    }
    bound->name =
        part ? device.name
             : driver.deviceClass + "/" + std::to_string(nextClassIndex_[driver.deviceClass]++);
    bound->transport = std::make_unique<desktop::base::rpc::Client>(
        executor_, response.handles.provider.take(), desktop::rpc::DeviceProvider::kInterfaceId);
    bound->connect = std::make_unique<desktop::rpc::DeviceProvider::Client>(*bound->transport);
    bound->transport->start();

    for (auto presented : response.results().getPresents()) {
      std::string presentedClass = presented.cStr();
      auto repeated =
          std::any_of(bound->presented.begin(), bound->presented.end(),
                      [&](const auto &earlier) { return earlier.deviceClass == presentedClass; });
      if (!driver.mayPresent(presentedClass) || repeated || part) {
        desktop::base::logError("%s presented %s as %s, which its manifest does not "
                                "present, it already did or a part has no name for.",
                                driver.service.c_str(), bound->name.c_str(),
                                presentedClass.c_str());
        continue;
      }
      bound->presented.push_back(
          {presentedClass + "/" + std::to_string(nextClassIndex_[presentedClass]++),
           presentedClass});
      desktop::base::logDebug("%s presents %s as %s too.", bound->name.c_str(),
                              presentedClass.c_str(), bound->presented.back().name.c_str());
    }

    // Logs the pool address too, since the 4 GB bound is only observable here: a machine
    // with all its memory below 4 GB satisfies it trivially, so only a boot with memory
    // above that checks it.
    desktop::base::logDebug("%s took %s as %s, DMA at %llx.", driver.service.c_str(),
                            device.name.c_str(), bound->name.c_str(),
                            static_cast<unsigned long long>(dmaAddress));

    if (queue_[at].removed) {
      bound->active = false;
      bound->accepting = false;
    }

    // A driver can end once it has answered and before its answer is read here.
    if (driver.ended == driver.opened) {
      stopEnumerating(*bound);
    }

    bound_.push_back(std::move(bound));
    queue_[at].taken = true;
    queue_[at].line.reset();

    // Only a reset stops what an ended driver left the device doing. Until a driver says
    // it reset the device, the memory the ended one had stays where the device may write.
    if (response.results().getReset()) {
      releaseRetired(at, device, (driver.service + " reset it").c_str());
    } else if (!queue_[at].retired.empty()) {
      desktop::base::logDebug("%s did not reset %s, so the memory %zu ended driver(s) "
                              "left it is still kept.",
                              driver.service.c_str(), device.name.c_str(),
                              queue_[at].retired.size());
    }
    if (queue_[at].removed) {
      executor_.spawn(detachAfterCrossedBind(*bound_.back()));
    } else {
      membershipChanged();
    }
    co_return Offer::kTaken;
  }

  // The pass for the archive's drivers, ending the first of main's two turns on this executor. No
  // requests are answered until the boot pass is done: the Loader is inside the open() that started
  // this process, waiting on the connect, so holding that reply ensures the first caller's list()
  // sees a fully enumerated machine.
  desktop::base::Task bootBind() {
    auto bound = co_await bindPass(true);

    desktop::base::logInfo("%llu device(s) bound out of %llu found in the boot pass.",
                           static_cast<unsigned long long>(bound),
                           static_cast<unsigned long long>(queue_.size()));

    bootComplete_ = true;
    executor_.stop();
    co_return;
  }

  // The kernel's record of a device, which carries its PCI requester, or where its registers are,
  // and its I/O ports to the driver.
  // One per offer, since a declining driver closes what it was sent.
  desktop::base::Device createDevice(const Pending &device) {
    desktop::DeviceDescription description{};
    description.requester = device.messageRequester;
    description.registers = device.registers.empty() ? 0 : device.registers[0].address;

    // The firmware describes few ports for any device, so a longer list is a mistake in the
    // description rather than something to support. The driver gets the first runs and is refused
    // the rest.
    if (device.ports.size() > desktop::kMaxDevicePorts) {
      desktop::base::logError("%s decodes %zu port ranges; only the first %u are granted.",
                              device.name.c_str(), device.ports.size(), desktop::kMaxDevicePorts);
    }

    for (const auto &run : device.ports) {
      if (description.portCount == desktop::kMaxDevicePorts) {
        break;
      }

      description.ports[description.portCount++] = {run.base, run.count};
    }

    return desktop::base::DeviceRef::create(system_, description);
  }

  // Creates a device's register window on demand. bind carries the first; this is how a driver
  // reaches the rest, which for a PCI function means every base address register.
  desktop::base::rpc::Handled regionOf(const Pending &device, uint32_t index,
                                       desktop::rpc::DeviceManager::RegionContext context) {
    if (index >= device.registers.size()) {
      context.fail(desktop::SystemCallError::kOutOfBounds);
      co_return;
    }

    try {
      auto address = device.registers[index].address;
      auto page = address & ~uint64_t{kPageSize - 1};
      auto offset = address - page;
      auto pageset = desktop::base::PagesetRef::createPhysical(
          system_, static_cast<uintptr_t>(page),
          static_cast<size_t>(offset + device.registers[index].size));

      context.results().setOffset(offset);
      context.results().setSize(device.registers[index].size);
      context.handles.pages = std::move(pageset);
    } catch (const std::exception &thrown) {
      desktop::base::logError(
          "%s's window %u at %llx+%llu could not be minted: %s.", device.name.c_str(), index,
          static_cast<unsigned long long>(device.registers[index].address),
          static_cast<unsigned long long>(device.registers[index].size), thrown.what());
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }

    context.reply();
    co_return;
  }

  // Claims a line of a device beyond its first for the driver asking. The kernel gives a line to
  // one object, which goes with the driver's handle.
  desktop::base::rpc::Handled interruptOf(const Pending &device, uint32_t index,
                                          desktop::rpc::DeviceManager::InterruptContext context) {
    if (!index || (index > device.moreInterrupts.size())) {
      context.fail(desktop::SystemCallError::kOutOfBounds);
      co_return;
    }

    const auto &line = device.moreInterrupts[index - 1];
    try {
      context.handles.interrupt =
          desktop::base::InterruptRef::create(system_, line.number, line.flags);
    } catch (const desktop::AlreadyExistsException &) {
      desktop::base::logWarning("%s's interrupt %u is held already.", device.name.c_str(),
                                line.number);
      context.fail(desktop::SystemCallError::kExists);
      co_return;
    } catch (const std::exception &thrown) {
      desktop::base::logError("%s's interrupt %u could not be claimed: %s.", device.name.c_str(),
                              line.number, thrown.what());
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    context.reply();
    co_return;
  }

  // Whether `publisher` published device `id`, which a device it publishes may then name as its
  // supplier.
  bool published(uint64_t publisher, uint64_t id) const {
    const auto *device = pendingOf(id);
    return device && publisher && (device->publisher == publisher) && !device->removed;
  }

  // A bus driver reporting a device on its bus.
  //
  // It joins the same list as everything else and is matched against the same manifests by the same
  // rule. A binding pass walks the list by index, so a device published while one runs is started
  // by it, as soon as its bus has been.
  //
  // `presents` are the classes the bus serves for it itself, already checked against the bus's
  // manifest, each given a name here.
  uint64_t add(Pending device, uint64_t publisher, const std::vector<std::string> &presents) {
    device.id = nextDeviceId_++;
    device.publisher = publisher;
    auto id = device.id;

    std::string identifiers;
    for (const auto &identifier : device.identifiers) {
      identifiers += ' ';
      identifiers += identifier;
    }
    for (const auto &presented : presents) {
      device.busPresented.push_back(
          {presented + "/" + std::to_string(nextClassIndex_[presented]++), presented});
      identifiers += " as ";
      identifiers += device.busPresented.back().name;
    }

    desktop::base::logInfo("A bus published %s:%s.", device.name.c_str(), identifiers.c_str());
    auto named = !device.busPresented.empty();
    queue_.push_back(std::move(device));
    bindingChanged_.notify();
    if (named) {
      membershipChanged();
    }

    if (bootComplete_ && !bindScheduled_) {
      bindScheduled_ = true;
      executor_.spawn(bindPublished());
    }

    return id;
  }

  desktop::base::rpc::Handled removeFrom(uint64_t publisher, uint64_t id,
                                         desktop::rpc::DeviceManager::RemoveContext context) {
    size_t pendingIndex = queue_.size();
    for (size_t index = 0; index < queue_.size(); ++index) {
      if (queue_[index].id == id) {
        pendingIndex = index;
        break;
      }
    }

    if (pendingIndex == queue_.size()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    if (!publisher || (queue_[pendingIndex].publisher != publisher)) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }

    (void)co_await removeDevice(id);
    context.reply();
    co_return;
  }

  // Takes a device out of the directory because it is gone: its bus removed it, or the bus's own
  // driver ended. Its driver is asked to detach, and what the device published goes with it.
  desktop::base::Async<bool> removeDevice(uint64_t id) {
    auto pending = std::find_if(queue_.begin(), queue_.end(),
                                [&](const auto &candidate) { return candidate.id == id; });
    if ((pending == queue_.end()) || pending->removed) {
      co_return false;
    }

    pending->removed = true;
    pending->line.reset();
    pending->retired.clear();
    pending->childTransport.reset();
    if (!pending->busPresented.empty()) {
      membershipChanged();
    }

    Bound *bound = nullptr;
    for (auto &candidate : bound_) {
      if ((candidate->deviceId == id) && candidate->active) {
        bound = candidate.get();
        break;
      }
    }

    if (bound) {
      bound->accepting = false;
      (void)co_await detachBound(*bound);
      bound->active = false;
      membershipChanged();
    }

    (void)co_await removePublishedBy(id);
    co_return true;
  }

  // Removes every device a bus published while bound to device `id`, for a bus that is gone.
  // Returns how many.
  desktop::base::Async<size_t> removePublishedBy(uint64_t id) {
    std::vector<uint64_t> children;
    for (const auto &candidate : queue_) {
      auto bus = publishedBy_.find(candidate.publisher);
      if (candidate.publisher && (bus != publishedBy_.end()) && (bus->second == id) &&
          !candidate.removed) {
        children.push_back(candidate.id);
      }
    }

    for (auto child : children) {
      (void)co_await removeDevice(child);
    }
    co_return children.size();
  }

  // Waits for a driver's program to end, which closes the connection this manager opened to it.
  // `opened` names the connection, so one replaced since is left alone.
  desktop::base::Task watchDriver(size_t which, uint64_t opened) {
    auto status = co_await desktop::base::Awaitable(executor_, drivers_[which].transport->channel(),
                                                    desktop::kSignalPeerClosed);
    if ((status != desktop::SystemCallError::kSuccess) || (drivers_[which].opened != opened)) {
      co_return;
    }

    // Before driverEnded waits for the binding lock, since the pass holding it may be waiting for
    // this driver to say a bus is enumerated.
    drivers_[which].ended = opened;
    for (auto &bound : bound_) {
      if (bound->active && (bound->driver == drivers_[which].service)) {
        stopEnumerating(*bound);
      }
    }

    (void)co_await driverEnded(which);
    if (bootComplete_) {
      (void)co_await bindPass(false);
      if (rescanned_) {
        (void)co_await settle();
      }
    }
  }

  // A driver's program ended, so every device it took is withdrawn and offered again, which opens
  // the driver's name again and so starts it again unless the Loader has given up on it. Each
  // device is asked of its bus to be powered down meanwhile, which stops a device that can be
  // stopped, and the kernel's record of it is kept, which keeps its memory in place for a device
  // that cannot. Everything a bus published goes. See drivers/README.md#when-a-driver-ends.
  desktop::base::Async<bool> driverEnded(size_t which) {
    auto held = co_await bindingLock_.lock();
    auto &driver = drivers_[which];
    driver.provider.reset();
    driver.transport.reset();

    std::vector<uint64_t> devices;
    for (auto &bound : bound_) {
      if (!bound->active || (bound->driver != driver.service)) {
        continue;
      }

      bound->accepting = false;
      bound->active = false;
      bound->connect.reset();
      bound->transport.reset();

      auto pending = std::find_if(queue_.begin(), queue_.end(), [&](const auto &candidate) {
        return candidate.id == bound->deviceId;
      });
      if (pending != queue_.end()) {
        pending->taken = false;
        pending->idleAsked = true;
        std::erase(pending->tried, which);
        pending->retired.push_back(
            std::make_shared<desktop::base::Device>(std::move(bound->access)));
      }
      devices.push_back(bound->deviceId);
    }

    desktop::base::logWarning("%s ended; offering its %zu device(s) again.",
                              drivers_[which].service.c_str(), devices.size());
    if (!devices.empty()) {
      membershipChanged();
    }

    // Indexed by identity, since the awaits below can publish into the queue and the bound list.
    for (auto id : devices) {
      (void)co_await removePublishedBy(id);

      auto pending = std::find_if(queue_.begin(), queue_.end(),
                                  [&](const auto &candidate) { return candidate.id == id; });
      if ((pending != queue_.end()) && !pending->removed) {
        auto device = *pending;
        auto idled = co_await idleOnBus(device);
        for (auto &candidate : queue_) {
          if (candidate.id == id) {
            candidate.idled = idled;
          }
        }
      }
    }
    co_return true;
  }

  // Logs the isolation groups of more than one function among what the bus `publisher` published:
  // functions that can reach one another's registers without passing an IOMMU, so a driver can
  // make its device write a peer's registers in the same group. See drivers/pcibus/groups.h.
  void reportGroups(uint64_t publisher, const std::string &bus) {
    std::map<uint32_t, std::vector<std::string>> groups;
    for (const auto &device : queue_) {
      if ((device.publisher == publisher) && device.isolationGroup && !device.removed) {
        groups[device.isolationGroup].push_back(device.name);
      }
    }

    std::string shared;
    size_t count = 0;
    for (const auto &[group, members] : groups) {
      if (members.size() < 2) {
        continue;
      }

      shared += count++ ? "; " : " ";
      for (size_t at = 0; at < members.size(); ++at) {
        shared += (at ? ", " : "") + members[at];
      }
    }

    if (count) {
      desktop::base::logInfo("%zu group(s) of functions on %s can reach one another's registers "
                             "without passing an IOMMU:%s.",
                             count, bus.c_str(), shared.c_str());
    } else if (!groups.empty()) {
      desktop::base::logDebug("Every function on %s is alone in its isolation group.", bus.c_str());
    }
  }

  // Stops waiting for a bus whose driver ended to say it has published everything.
  void stopEnumerating(Bound &bound) {
    if (bound.enumerated && !*bound.enumerated) {
      *bound.enumerated = true;
      busFinished();
    }
  }

  // A bus reporting that it has published everything, which releases a pass waiting for it.
  void busFinished() {
    if (enumerating_) {
      --enumerating_;
    }

    // The pass decides whether this was the last bus when it runs.
    bindingChanged_.notify();
  }

  // The manager's end of one driver's connection about one device; see Conversation.
  desktop::base::Channel openDeviceChannel(const Pending &device, bool bus,
                                           std::vector<std::string> presents);

  // One name: an active bound device's own, one of a class it presents, or one a bus published a
  // device with, which `device`, the bus, serves for device `child`.
  struct Named {
    Bound *device = nullptr;
    const std::string *name = nullptr;
    const std::string *deviceClass = nullptr;
    uint64_t child = 0;
  };

  // The active bound bus that published `device`, or null.
  Bound *busOf(const Pending &device) const {
    auto bus = publishedBy_.find(device.publisher);
    if (!device.publisher || (bus == publishedBy_.end())) {
      return nullptr;
    }
    for (const auto &candidate : bound_) {
      if ((candidate->deviceId == bus->second) && candidate->active) {
        return candidate.get();
      }
    }
    return nullptr;
  }

  // The names of class `wanted`, or every name if it is empty: each bound device's own before those
  // it presents, then those buses published devices with.
  std::vector<Named> named(std::string_view wanted) const {
    std::vector<Named> matched;
    for (const auto &device : bound_) {
      if (!device->active) {
        continue;
      }
      if (!device->deviceClass.empty() && (wanted.empty() || (device->deviceClass == wanted))) {
        matched.push_back({device.get(), &device->name, &device->deviceClass});
      }
      for (const auto &presented : device->presented) {
        if (wanted.empty() || (presented.deviceClass == wanted)) {
          matched.push_back({device.get(), &presented.name, &presented.deviceClass});
        }
      }
    }
    for (const auto &device : queue_) {
      if (device.removed || device.busPresented.empty()) {
        continue;
      }
      auto *bus = busOf(device);
      if (!bus) {
        continue;
      }
      for (const auto &presented : device.busPresented) {
        if (wanted.empty() || (presented.deviceClass == wanted)) {
          matched.push_back({bus, &presented.name, &presented.deviceClass, device.id});
        }
      }
    }
    return matched;
  }

  // The active bound device called `name`, with its class by that name, or no device.
  Named find(std::string_view name) const {
    for (const auto &candidate : named({})) {
      if (*candidate.name == name) {
        return candidate;
      }
    }
    return {};
  }

  // The class of the bound device called `name`, or null if no device has that name.
  const std::string *classOf(const std::string &name) const { return find(name).deviceClass; }

  desktop::base::rpc::Handled list(ListContext context) override {
    auto matched = named(context.params().getClass().cStr());
    auto names = context.results().initDevices(static_cast<unsigned>(matched.size()));
    for (unsigned i = 0; i < matched.size(); ++i) {
      names.set(i, matched[i].name->c_str());
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled describe(DescribeContext context) override {
    auto matched = named(context.params().getClass().cStr());
    auto listed = context.results().initDevices(static_cast<unsigned>(matched.size()));
    for (unsigned i = 0; i < matched.size(); ++i) {
      const auto &bound = *matched[i].device;
      listed[i].setName(matched[i].name->c_str());
      listed[i].setClass(matched[i].deviceClass->c_str());
      listed[i].setDriver(bound.driver.c_str());

      // The rest is in the queue entry the binding came from, or the bus's child the name is for,
      // found by identity rather than copied: the queue keeps removed entries, so any identity that
      // was ever bound still resolves.
      auto id = matched[i].child ? matched[i].child : bound.deviceId;
      const Pending *found = nullptr;
      for (const auto &pending : queue_) {
        if (pending.id == id) {
          found = &pending;
          break;
        }
      }

      if (!found) {
        continue;
      }

      listed[i].setFirmwareName(found->name.c_str());
      listed[i].setHasInterrupt(found->hasInterrupt);
      listed[i].setInterruptNumber(found->interruptNumber);

      auto identifiers =
          listed[i].initIdentifiers(static_cast<unsigned>(found->identifiers.size()));
      for (unsigned at = 0; at < found->identifiers.size(); ++at) {
        identifiers.set(at, found->identifiers[at].c_str());
      }

      // The first register window, which the driver receives. A device published by a bus rather
      // than described by firmware may have none.
      if (!found->registers.empty()) {
        listed[i].setRegisterAddress(found->registers.front().address);
        listed[i].setRegisterSize(found->registers.front().size);
      }
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled open(OpenContext context) override {
    return openFor(std::move(context), 0, {}, {}, nullptr);
  }

  // Opens the device for a caller whose session, program, `devices` scopes and process the Loader
  // named, which the driver is told. `payer` is null for the manager's own opens and the Loader's.
  desktop::base::rpc::Handled openFor(OpenContext context, uint64_t session,
                                      std::string application, std::vector<std::string> scopes,
                                      std::shared_ptr<const desktop::base::Process> payer) {
    std::string wanted = context.params().getName().cStr();

    auto found = find(wanted);
    Bound *device = (found.device && found.device->accepting) ? found.device : nullptr;
    if (!device) {
      desktop::base::logDebug("No device is named %s.", wanted.c_str());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    auto pair = desktop::base::Channel::create();

    // The driver is handed the caller's end, as a service is. Awaiting the reply means success
    // indicates the driver accepted the caller, not just that a message was written.
    auto request = device->connect->connectRequest();
    request.handles.client = std::move(pair.second);
    request.setClass(*found.deviceClass);
    request.setChild(found.child);
    request.setSession(session);
    request.setApplication(application);
    auto given = request.initScopes(static_cast<unsigned>(scopes.size()));
    for (unsigned index = 0; index < scopes.size(); ++index) {
      given.set(index, scopes[index]);
    }
    if (payer) {
      try {
        request.handles.payer =
            payer->duplicate(desktop::ProcessRights::kCharge | desktop::ProcessRights::kDuplicate |
                             desktop::ProcessRights::kTransfer);
      } catch (const std::exception &) {
        context.fail(desktop::SystemCallError::kNoMemory);
        co_return;
      }
    }

    auto response = co_await request.send();
    if (!response.ok()) {
      desktop::base::logWarning("%s refused a connection: %ld.", wanted.c_str(),
                                static_cast<long>(response.status()));
      context.fail(response.status());
      co_return;
    }

    context.handles.device = std::move(pair.first);
    context.reply();
    co_return;
  }

  // Binds the rest of the machine once there is a volume to read drivers from.
  //
  // The same pass as at boot, without the archive filter. The Loader decides when to call it, since
  // the Loader mounted the volume and adopted the catalog.
  desktop::base::rpc::Handled rescan(RescanContext context) override {
    auto drivers = co_await readInstalledManifests();
    if (drivers) {
      desktop::base::logInfo("The installed volume declares %llu more driver(s).",
                             static_cast<unsigned long long>(drivers));
    }

    auto added = co_await bindPass(false);

    desktop::base::logInfo("The rescan bound %llu more; %llu of %llu device(s) are bound.",
                           static_cast<unsigned long long>(added),
                           static_cast<unsigned long long>(bound_.size()),
                           static_cast<unsigned long long>(queue_.size()));

    rescanned_ = true;
    context.results().setBound(static_cast<unsigned>(bound_.size()));
    context.reply();

    // After the reply, so the Loader does not wait on buses settling devices it does not use.
    (void)co_await settle();
    co_return;
  }

  desktop::base::rpc::Handled watch(WatchContext context) override {
    std::string wanted = context.params().getClass().cStr();
    auto generation = context.params().getGeneration();

    if (generation == generation_) {
      auto signal = desktop::base::Channel::create();
      membershipWaiters_.push_back(std::move(signal.first));
      (void)co_await desktop::base::Awaitable(executor_, signal.second.handle());
    }

    auto matched = named(wanted);
    context.results().setGeneration(generation_);
    auto names = context.results().initDevices(static_cast<unsigned>(matched.size()));
    for (unsigned i = 0; i < matched.size(); ++i) {
      names.set(i, matched[i].name->c_str());
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled prepareToStop(PrepareToStopContext context) override {
    // A snapshot, since a device can be bound or removed while this waits. Bound entries are held
    // indirectly and never erased, so the pointers survive the awaits.
    auto devices = dependencyOrder();

    uint32_t prepared = 0;
    for (auto at = devices.rbegin(); at != devices.rend(); ++at) {
      auto &device = **at;
      if (!device.active || !device.connect) {
        continue;
      }

      auto response = co_await device.connect->prepareToStopRequest().send();
      if (response.ok()) {
        ++prepared;
      } else if (response.status() != desktop::SystemCallError::kNotFound) {
        desktop::base::logWarning("Preparing %s for the machine stopping failed with %ld.",
                                  device.name.c_str(), static_cast<long>(response.status()));
      }
    }

    desktop::base::logDebug("Prepared %u device(s) for the machine stopping.", prepared);
    context.results().setPrepared(prepared);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled suspend(SuspendContext context) override {
    auto force = context.params().getForce();
    if (suspending_) {
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    // No device is bound while devices are suspended: a driver binding now would find its device
    // about to lose power, and the suspended ones could not answer it.
    suspending_ = true;
    auto held = co_await bindingLock_.lock();

    auto *firmware = co_await reachFirmware();
    if (!firmware) {
      suspending_ = false;
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }

    // How the machine sleeps, which the drivers are told: to idle, a device keeps its power.
    auto state = co_await firmware->sleepStateRequest().send();
    if (!state.ok() || !state.results().getOffered()) {
      suspending_ = false;
      context.fail(state.ok() ? desktop::SystemCallError::kNoCall : state.status());
      co_return;
    }
    auto idle = state.results().getIdle();

    auto devices = dependencyOrder();

    // Children before the buses they are on and consumers before their suppliers, one at a time,
    // as prepareToStop: a driver loaded from a volume is bound after the disk drivers and so
    // suspended before them, and must be, since its code may page in from a disk. Each answer about
    // waking and power goes to the device's bus, which is asked after it; see
    // DeviceProvider.suspend.
    std::vector<Bound *> suspended;
    std::map<uint64_t, ::Wake> answers;
    std::map<uint64_t, std::vector<uint64_t>> wakers;
    std::map<uint64_t, std::vector<uint64_t>> quiet;
    std::map<uint64_t, std::vector<uint64_t>> unpowered;
    std::vector<uint32_t> wakeLines;
    uint32_t forced = 0;
    auto refused = false;
    desktop::base::SuspendProbe probe;
    auto probing = idle && probe.wanted();
    if (probing) {
      co_await measure(probe, "with every device awake");
    }
    for (auto at = devices.rbegin(); at != devices.rend(); ++at) {
      auto &device = **at;
      if (!device.active || !device.connect) {
        continue;
      }

      auto request = device.connect->suspendRequest();
      fillIds(request.initWakers(static_cast<unsigned>(wakers[device.deviceId].size())),
              wakers[device.deviceId]);
      fillIds(request.initQuiet(static_cast<unsigned>(quiet[device.deviceId].size())),
              quiet[device.deviceId]);
      fillIds(request.initUnpowered(static_cast<unsigned>(unpowered[device.deviceId].size())),
              unpowered[device.deviceId]);
      request.setIdle(idle);
      std::optional<DeviceSpan> span(std::in_place, "suspend", traceName(device));
      auto response = co_await request.send();
      span.reset();
      if (response.ok()) {
        suspended.push_back(&device);
        auto wake = response.results().getWake();
        answers[device.deviceId] = wake;
        const auto *entry = pendingOf(device.deviceId);
        auto *bus = entry ? busOf(*entry) : nullptr;
        if (bus && (wake == ::Wake::WAKE)) {
          wakers[bus->deviceId].push_back(device.deviceId);
        } else if (bus && (wake == ::Wake::NEVER)) {
          quiet[bus->deviceId].push_back(device.deviceId);
        }
        if (bus && idle && !response.results().getKeepsPower()) {
          unpowered[bus->deviceId].push_back(device.deviceId);
        }

        // A device that wakes the machine through its own wired line, as the i8042 does for a
        // keyboard, needs the line left on through a suspend to idle.
        if ((wake == ::Wake::WAKE) && entry && entry->hasInterrupt &&
            (std::find(wakeLines.begin(), wakeLines.end(), entry->interruptNumber) ==
             wakeLines.end())) {
          wakeLines.push_back(entry->interruptNumber);
        }
        if (probing) {
          co_await measure(probe, "after " + device.driver + " suspended " + device.name);
        }
        continue;
      }

      if (response.status() == desktop::SystemCallError::kNotFound) {
        if (force) {
          desktop::base::logWarning("%s cannot suspend (%s cannot resume it); suspending anyway.",
                                    device.name.c_str(), device.driver.c_str());
          ++forced;
          continue;
        }

        desktop::base::logInfo("Not suspending: %s cannot resume %s.", device.driver.c_str(),
                               device.name.c_str());
      } else {
        desktop::base::logError("Suspending %s failed with %ld; not suspending.",
                                device.name.c_str(), static_cast<long>(response.status()));
      }

      refused = true;
      break;
    }

    auto error = desktop::SystemCallError::kNoCall;
    if (!refused) {
      auto functions = wakingFunctions(suspended, answers);
      desktop::base::logInfo("Suspended %llu device(s); %zu PCI function(s) may wake the machine.",
                             static_cast<unsigned long long>(suspended.size()), functions.size());
      auto request = firmware->suspendRequest();
      auto list = request.initWakers(static_cast<unsigned>(functions.size()));
      for (unsigned i = 0; i < functions.size(); ++i) {
        list[i].setSegment(functions[i].first);
        list[i].setRequester(functions[i].second);
      }
      auto lines = request.initWakeLines(static_cast<unsigned>(wakeLines.size()));
      for (unsigned i = 0; i < wakeLines.size(); ++i) {
        lines.set(i, wakeLines[i]);
      }
      auto slept = co_await request.send();
      error = slept.status();
    }

    auto failed = co_await resumeAll(suspended);
    flushSpans();

    suspending_ = false;
    if (error != desktop::SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    context.results().setSuspended(static_cast<uint32_t>(suspended.size()));
    context.results().setRefused(forced);
    context.results().setFailed(failed);
    context.reply();
    co_return;
  }

private:
  // Waits out the probe's period after a step of a suspend to idle, and logs how the package
  // rested.
  desktop::base::Async<bool> measure(desktop::base::SuspendProbe &probe, std::string step) {
    probe.begin();
    auto timer = desktop::base::Timer::create();
    timer.setAfter(probe.period());
    (void)co_await desktop::base::Awaitable(executor_, timer.handle());
    probe.report(step);
    co_return true;
  }

  desktop::base::Task bindPublished() {
    (void)co_await bindPass(false);
    bindScheduled_ = false;
    if (rescanned_) {
      (void)co_await settle();
    }
    co_return;
  }

  // The firmware device's Acpi interface, connected on first use and kept. Null on a machine with
  // no firmware device, such as the virt board.
  desktop::base::Async<desktop::rpc::Acpi::Client *> reachFirmware() {
    if (firmware_) {
      co_return firmware_.get();
    }

    auto device = std::find_if(bound_.begin(), bound_.end(), [](const auto &candidate) {
      return candidate->active && candidate->connect && (candidate->name == "firmware/0");
    });
    if (device == bound_.end()) {
      co_return nullptr;
    }

    auto pair = desktop::base::Channel::create();
    auto request = (*device)->connect->connectRequest();
    request.handles.client = std::move(pair.second);
    request.setClass((*device)->deviceClass);
    auto response = co_await request.send();
    if (!response.ok() || firmware_) {
      co_return firmware_.get();
    }

    firmwareTransport_ = std::make_unique<desktop::base::rpc::Client>(
        executor_, std::move(pair.first), desktop::rpc::Acpi::kInterfaceId);
    firmware_ = std::make_unique<desktop::rpc::Acpi::Client>(*firmwareTransport_);
    firmwareTransport_->start();
    co_return firmware_.get();
  }

  const Pending *pendingOf(uint64_t id) const {
    auto found = std::find_if(queue_.begin(), queue_.end(),
                              [&](const auto &candidate) { return candidate.id == id; });
    return (found == queue_.end()) ? nullptr : &*found;
  }

  static void fillIds(capnp::List<uint64_t>::Builder list, const std::vector<uint64_t> &ids) {
    for (unsigned i = 0; i < ids.size(); ++i) {
      list.set(i, ids[i]);
    }
  }

  // The PCI functions a suspend leaves armed to wake the machine, by host bridge segment and
  // requester: each that answered `wake` on a bus that did too, having set it to signal a PME. The
  // firmware arms the event that signal reaches. The bus is the function's host bridge, whose
  // entry carries the segment.
  std::vector<std::pair<uint16_t, uint16_t>>
  wakingFunctions(const std::vector<Bound *> &suspended,
                  const std::map<uint64_t, ::Wake> &answers) {
    auto woke = [&](uint64_t id) {
      auto found = answers.find(id);
      return (found != answers.end()) && (found->second == ::Wake::WAKE);
    };

    std::vector<std::pair<uint16_t, uint16_t>> functions;
    for (const auto *device : suspended) {
      const auto *entry = pendingOf(device->deviceId);
      if (!entry || (entry->messageRequester > 0xffff) || !woke(device->deviceId)) {
        continue;
      }

      const auto *bus = busOf(*entry);
      const auto *bridge = bus ? pendingOf(bus->deviceId) : nullptr;
      if (!bridge || !woke(bus->deviceId)) {
        continue;
      }

      desktop::base::logDebug("%s may wake the machine.", device->name.c_str());
      functions.emplace_back(bridge->pciSegment, static_cast<uint16_t>(entry->messageRequester));
    }
    return functions;
  }

  // The bound bus that published `device`, or null for a device the kernel's table described or
  // whose bus has no driver.
  Bound *busOf(const Pending &device) {
    auto busId = publishedBy_.find(device.publisher);
    if (!device.publisher || (busId == publishedBy_.end())) {
      return nullptr;
    }

    auto bus = std::find_if(bound_.begin(), bound_.end(), [&](const auto &bound) {
      return bound->active && bound->connect && (bound->deviceId == busId->second);
    });
    return (bus == bound_.end()) ? nullptr : bus->get();
  }

  // The active bound record of device `id`, or null.
  Bound *boundOf(uint64_t id) {
    auto found = std::find_if(bound_.begin(), bound_.end(), [&](const auto &bound) {
      return bound->active && bound->connect && (bound->deviceId == id);
    });
    return (found == bound_.end()) ? nullptr : found->get();
  }

  // What a bound device depends on: the bound bus that published it, and the supplier its bus
  // named, where bound. A device starts and resumes after these, and suspends before them.
  std::vector<Bound *> dependenciesOf(const Bound &device) {
    std::vector<Bound *> dependencies;
    const auto *entry = pendingOf(device.deviceId);
    if (!entry) {
      return dependencies;
    }

    if (auto *bus = busOf(*entry)) {
      dependencies.push_back(bus);
    }
    if (auto *supplier = entry->supplier ? boundOf(entry->supplier) : nullptr) {
      dependencies.push_back(supplier);
    }
    return dependencies;
  }

  // The active bound devices, each after what it depends on. Binding passes bind in that order, so
  // this is bind order but for a bus or supplier bound again after its driver ended.
  std::vector<Bound *> dependencyOrder() {
    std::vector<Bound *> ordered;
    std::set<const Bound *> placed;
    auto place = [&](auto &self, Bound *device) -> void {
      if (!placed.insert(device).second) {
        return;
      }

      for (auto *dependency : dependenciesOf(*device)) {
        self(self, dependency);
      }
      ordered.push_back(device);
    };

    for (auto &device : bound_) {
      if (device->active && device->connect) {
        place(place, device.get());
      }
    }
    return ordered;
  }

  // A device's name in trace spans: the name it was found or published under, which the log uses
  // too.
  std::string traceName(const Bound &device) const {
    const auto *entry = pendingOf(device.deviceId);
    return entry ? entry->name : device.name;
  }

  // The devices a suspend is resuming: those not yet resumed, which what depends on them waits for.
  struct Resuming {
    explicit Resuming(desktop::base::Executor &executor) : changed(executor) {}

    std::set<const Bound *> waiting;
    uint32_t failed = 0;
    desktop::base::Waiters changed;
  };

  // Resumes every device in `suspended`, each as soon as what it depends on has resumed, alongside
  // the others, and returns how many failed. A bus restores what its children need from it first,
  // such as their PCI configuration, and a supplier is back before what depends on it.
  desktop::base::Async<uint32_t> resumeAll(const std::vector<Bound *> &suspended) {
    Resuming resuming(executor_);
    for (auto *device : suspended) {
      resuming.waiting.insert(device);
    }

    // Each device's dependencies are read now, before a bus resuming removes anything.
    for (auto *device : suspended) {
      executor_.spawn(resumeOne(*device, dependenciesOf(*device), resuming));
    }

    while (!resuming.waiting.empty()) {
      co_await resuming.changed;
    }
    co_return resuming.failed;
  }

  desktop::base::Task resumeOne(Bound &device, std::vector<Bound *> after, Resuming &resuming) {
    auto pending = [&] {
      return std::any_of(after.begin(), after.end(), [&](const Bound *dependency) {
        return resuming.waiting.count(dependency);
      });
    };
    while (pending()) {
      co_await resuming.changed;
    }

    // A bus resumed before it may have removed it, as a USB controller does with a device that did
    // not come back.
    if (device.active && device.connect) {
      DeviceSpan span("resume", traceName(device));
      auto response = co_await device.connect->resumeRequest().send();
      if (!response.ok()) {
        desktop::base::logError("Resuming %s failed with %ld.", device.name.c_str(),
                                static_cast<long>(response.status()));
        ++resuming.failed;
      }
    }

    resuming.waiting.erase(&device);
    resuming.changed.notify();
    co_return;
  }

  // Logs a bus's refusal other than kNotFound, which says only that it does not do what was asked.
  static void reportBus(desktop::SystemCallError status, const char *asked, const Pending &device) {
    if ((status != desktop::SystemCallError::kSuccess) &&
        (status != desktop::SystemCallError::kNotFound)) {
      desktop::base::logWarning("%s %s failed with %ld.", asked, device.name.c_str(),
                                static_cast<long>(status));
    }
  }

  // Asks a published device's bus to power it down. Returns whether the bus did; a bus that does
  // not, or a device the kernel's table described, answers false.
  desktop::base::Async<bool> idleOnBus(const Pending &device) {
    auto *bus = busOf(device);
    if (!bus) {
      co_return false;
    }

    desktop::base::logDebug("Asking %s to idle %s.", bus->name.c_str(), device.name.c_str());
    auto request = bus->connect->idleChildRequest();
    request.setDeviceId(device.id);
    auto response = co_await request.send();
    reportBus(response.status(), "Idling", device);
    co_return response.ok();
  }

  // Asks the bus of a device idleOnBus powered down to bring it back. Returns whether waking reset
  // it.
  desktop::base::Async<bool> wakeOnBus(const Pending &device) {
    auto *bus = busOf(device);
    if (!bus) {
      co_return false;
    }

    desktop::base::logDebug("Asking %s to wake %s.", bus->name.c_str(), device.name.c_str());
    auto request = bus->connect->wakeChildRequest();
    request.setDeviceId(device.id);
    auto response = co_await request.send();
    reportBus(response.status(), "Waking", device);
    co_return response.ok() && response.results().getReset();
  }

  // Lets go of the memory ended drivers left the device at `at`, which has been reset and so no
  // longer uses it. `copy` is a binding pass's copy of the entry, which holds the same records.
  // `how` says what reset it, for the log.
  void releaseRetired(size_t at, Pending &copy, const char *how) {
    auto held = queue_[at].retired.size();
    queue_[at].retired.clear();
    copy.retired.clear();
    if (held) {
      desktop::base::logDebug("%s: %s, so the memory %zu ended driver(s) left it is released.",
                              queue_[at].name.c_str(), how, held);
    }
  }

  // What follows a binding pass once the rescan has offered every device to every installed
  // driver: the devices still without one are powered down, and those bound since the last pass
  // that no IOMMU confines are named.
  desktop::base::Async<bool> settle() {
    (void)co_await idleUnbound();
    reportUnconfined();
    co_return true;
  }

  // Logs, once each, the bound devices that can reach memory and no IOMMU confines: once its driver
  // programs it to, such a device reads and writes any memory. A device counts as able to reach
  // memory when it is a PCI function or its driver was given a DMA pool, which leaves out those a
  // bus such as USB or AHCI published, whose bus's controller does their DMA.
  void reportUnconfined() {
    std::string named;
    size_t count = 0;
    for (auto &bound : bound_) {
      if (!bound->active || bound->reported) {
        continue;
      }

      bound->reported = true;
      if (!bound->reachesMemory || bound->translated) {
        continue;
      }

      named += (count++ ? ", " : " ") + bound->name;
      auto pending = std::find_if(queue_.begin(), queue_.end(), [&](const auto &candidate) {
        return candidate.id == bound->deviceId;
      });
      if (pending != queue_.end()) {
        named += " (" + pending->name + ")";
      }
    }

    if (count) {
      desktop::base::logInfo("%zu bound device(s) can reach any memory, since no IOMMU confines "
                             "them:%s.",
                             count, named.c_str());
    }
  }

  // Asks the bus of every device still without a driver to power it down, and returns how many it
  // did. Only after the rescan, when every installed driver has been offered every device; a device
  // published later is asked once its pass is done.
  desktop::base::Async<size_t> idleUnbound() {
    auto held = co_await bindingLock_.lock();
    std::string idled;
    size_t count = 0;

    // Indexed and reread, since the awaits below let buses publish.
    for (size_t at = 0; at < queue_.size(); ++at) {
      if (queue_[at].taken || queue_[at].removed || queue_[at].idleAsked) {
        continue;
      }

      queue_[at].idleAsked = true;
      auto device = queue_[at];
      if (co_await idleOnBus(device)) {
        queue_[at].idled = true;
        idled += (count++ ? ", " : " ") + device.name;
      }
    }

    if (count) {
      desktop::base::logInfo("Powered down %llu device(s) with no driver:%s.",
                             static_cast<unsigned long long>(count), idled.c_str());
    }
    co_return count;
  }

  desktop::base::Async<bool> detachBound(Bound &device) {
    if (device.connect) {
      auto request = device.connect->detachRequest();
      auto response = co_await request.send();
      if (!response.ok() && (response.status() != desktop::SystemCallError::kNotFound)) {
        desktop::base::logWarning("Detaching %s failed with %ld.", device.name.c_str(),
                                  static_cast<long>(response.status()));
      }
    }

    // Detached, so the driver has stopped the device and the memory it was given may go.
    device.connect.reset();
    device.transport.reset();
    device.access = {};
    co_return true;
  }

  desktop::base::Task detachAfterCrossedBind(Bound &device) {
    (void)co_await detachBound(device);
    co_return;
  }

  void membershipChanged() {
    ++generation_;
    membershipWaiters_.clear();
  }

  // Collect connections whose receive loops finished, including declined binds and exited drivers.
  // Do not destroy a server merely because stop() was requested: its detached loop may still be
  // queued. Nor while a call is still being answered: remove waits for the bound driver to detach.
  void collect() {
    std::erase_if(conversations_, [](const std::unique_ptr<Conversation> &conversation) {
      return conversation->server->finished() && conversation->server->idle();
    });
  }

  desktop::base::Executor &executor_;
  desktop::base::AsyncMutex bindingLock_;

  // Told whenever a binding pass may have something new to do: a device published, a bus done
  // enumerating, or a start finished, which releases the pass and whatever depends on that device.
  desktop::base::Waiters bindingChanged_;
  desktop::SystemHandle system_;
  desktop::base::rpc::Client registryTransport_;
  desktop::rpc::ServiceRegistry::Client registry_;
  std::vector<Driver> drivers_;
  std::vector<Pending> queue_;
  // Held indirectly so a Bound * stays valid across awaits during which the vector may grow: open()
  // holds one across the connect it sends, and a later binding pass may append meanwhile.
  std::vector<std::unique_ptr<Bound>> bound_;
  // The manager's end of every open driver connection. One vector rather than two, since the two
  // parts share a lifetime and must be destroyed together in Conversation's declaration order.
  std::vector<std::unique_ptr<Conversation>> conversations_;
  std::unordered_map<std::string, uint64_t> nextClassIndex_;
  uint64_t nextDeviceId_ = 1;
  uint64_t nextPublisherId_ = 1;

  // The device each publisher ID was handed out for: the bus its children's idleChild and wakeChild
  // go to.
  std::map<uint64_t, uint64_t> publishedBy_;
  uint64_t generation_ = 1;
  std::vector<desktop::base::Channel> membershipWaiters_;
  bool bootComplete_ = false;
  bool bindScheduled_ = false;

  // Whether the rescan has offered every device to the installed volume's drivers, after which a
  // device with no driver is idled. See idleUnbound.
  bool rescanned_ = false;

  // Buses bound in this pass that have not yet reported enumeration complete.
  size_t enumerating_ = 0;

  // A suspend in progress, and the firmware device it goes through.
  bool suspending_ = false;
  std::unique_ptr<desktop::base::rpc::Client> firmwareTransport_;
  std::unique_ptr<desktop::rpc::Acpi::Client> firmware_;
};

desktop::base::rpc::Handled DeviceChannel::publish(PublishContext context) {
  if (!bus_) {
    desktop::base::logError("%s is not a bus and may not publish.", device_.name.c_str());
    context.fail(desktop::SystemCallError::kAccessDenied);
    co_return;
  }

  Pending published;
  published.node = context.params().getParent();
  published.name = context.params().getName().cStr();

  for (auto identifier : context.params().getIdentifiers()) {
    published.identifiers.emplace_back(identifier.cStr());
  }

  for (auto region : context.params().getRegisters()) {
    published.registers.push_back({region.getAddress(), region.getSize(), region.getBusAddress()});
  }

  auto number = context.params().getInterruptNumber();
  if (number) {
    published.hasInterrupt = true;
    published.interruptNumber = number;
    published.interruptFlags = context.params().getInterruptFlags();
  }
  for (auto line : context.params().getMoreInterrupts()) {
    published.moreInterrupts.push_back({line.getNumber(), line.getFlags()});
  }

  for (auto range : context.params().getPorts()) {
    published.ports.push_back({range.getBase(), range.getCount()});
  }

  // A requester names a function to the interrupt controller and, on a machine with an IOMMU,
  // decides which memory it reaches, so a bus may name only the functions in its own configuration
  // space: on its segment, and on a bus its window covers, at a megabyte per bus as PCI Express
  // lays it out. Only a host bridge's window covers any.
  auto requester = context.params().getMessageRequester();
  if ((requester != desktop::kNoRequester) && !namesOwnFunction(requester)) {
    desktop::base::logError("%s published %s as PCI requester %x, which it does not reach.",
                            device_.name.c_str(), context.params().getName().cStr(), requester);
    context.fail(desktop::SystemCallError::kAccessDenied);
    co_return;
  }

  // A supplier is a device this bus published, so a bus cannot order its children after another
  // bus's.
  auto supplier = context.params().getSupplier();
  if (supplier && !manager_.published(publisher_, supplier)) {
    desktop::base::logError("%s named device %llu, which it did not publish, as %s's supplier.",
                            device_.name.c_str(), static_cast<unsigned long long>(supplier),
                            context.params().getName().cStr());
    context.fail(desktop::SystemCallError::kInvalid);
    co_return;
  }

  // A bus serves a class for its children only as its manifest presents it, as for itself.
  std::vector<std::string> presents;
  for (auto presented : context.params().getPresents()) {
    std::string presentedClass = presented.cStr();
    auto allowed = std::find(presents_.begin(), presents_.end(), presentedClass) != presents_.end();
    auto repeated = std::find(presents.begin(), presents.end(), presentedClass) != presents.end();
    if (!allowed || repeated) {
      desktop::base::logError("%s presented %s as %s, which its manifest does not present or it "
                              "already did.",
                              device_.name.c_str(), context.params().getName().cStr(),
                              presentedClass.c_str());
      continue;
    }
    presents.push_back(std::move(presentedClass));
  }

  published.supplier = supplier;
  published.messageRequester = requester;
  published.isolationGroup = context.params().getIsolationGroup();
  published.pciSegment = context.params().getPciSegment();
  published.pciStartBus = context.params().getPciStartBus();
  if (context.paramHandles.transport.valid()) {
    published.childTransport =
        std::make_shared<desktop::base::Channel>(context.paramHandles.transport.take());
  }

  auto id = manager_.add(std::move(published), publisher_, presents);
  context.results().setDeviceId(id);
  context.reply();
  co_return;
}

desktop::base::rpc::Handled DeviceChannel::enumerated(EnumeratedContext context) {
  if (!bus_) {
    desktop::base::logError("%s is not a bus and cannot report enumeration.", device_.name.c_str());
    context.fail(desktop::SystemCallError::kAccessDenied);
    co_return;
  }

  desktop::base::logDebug("%s has published everything on it.", device_.name.c_str());
  if (!*enumerated_) {
    *enumerated_ = true;
    manager_.reportGroups(publisher_, device_.name);
    manager_.busFinished();
  }
  context.reply();
  co_return;
}

desktop::base::rpc::Handled DeviceChannel::region(RegionContext context) {
  // Read before the context is passed on, since argument evaluation order is unspecified.
  auto index = context.params().getIndex();
  return manager_.regionOf(device_, index, std::move(context));
}

desktop::base::rpc::Handled DeviceChannel::interrupt(InterruptContext context) {
  auto index = context.params().getIndex();
  return manager_.interruptOf(device_, index, std::move(context));
}

desktop::base::rpc::Handled DeviceChannel::remove(RemoveContext context) {
  auto id = context.params().getDeviceId();
  return manager_.removeFrom(bus_ ? publisher_ : 0, id, std::move(context));
}

Manager::~Manager() = default;

desktop::base::Channel Manager::openDeviceChannel(const Pending &device, bool bus,
                                                  std::vector<std::string> presents) {
  // Before adding one, so each offer reclaims what earlier offers left. Nothing else grows this
  // list, so collecting here bounds it, whether or not the offer is taken.
  collect();

  auto pair = desktop::base::Channel::create();

  auto conversation = std::make_unique<Conversation>();
  auto publisher = bus ? nextPublisherId_++ : 0;
  if (publisher) {
    publishedBy_[publisher] = device.id;
  }
  conversation->device =
      std::make_unique<DeviceChannel>(*this, device, bus, publisher, std::move(presents));
  conversation->server = std::make_unique<desktop::rpc::DeviceManager::Server>(
      executor_, std::move(pair.first), *conversation->device);
  conversation->server->start();

  conversations_.push_back(std::move(conversation));
  return std::move(pair.second);
}

// One caller's view of the device directory: the Manager's, limited by the scopes the caller's
// manifest declared for `devices`, which the Loader passed with the connection. Any caller may
// list, describe and watch, since that reports facts rather than granting access. Opening a device
// needs its class as a scope, and the calls that change every device need kRescanScope or
// kSuspendScope. See library/loader.md#declared-use.
class CallerRegistry final : public desktop::rpc::DeviceRegistry::Service {
public:
  CallerRegistry(Manager &manager, uint64_t session, std::string application,
                 std::vector<std::string> scopes, desktop::base::Process payer)
      : manager_(manager), session_(session), application_(std::move(application)),
        scopes_(std::move(scopes)),
        payer_(payer.valid() ? std::make_shared<const desktop::base::Process>(std::move(payer))
                             : nullptr) {}

  desktop::base::rpc::Handled list(ListContext context) override {
    return manager_.list(std::move(context));
  }

  desktop::base::rpc::Handled describe(DescribeContext context) override {
    return manager_.describe(std::move(context));
  }

  desktop::base::rpc::Handled watch(WatchContext context) override {
    return manager_.watch(std::move(context));
  }

  desktop::base::rpc::Handled open(OpenContext context) override {
    std::string wanted = context.params().getName().cStr();
    // An unknown name is left to the Manager to refuse, as it would be for any caller.
    if (const auto *deviceClass = manager_.classOf(wanted)) {
      if (!allowed(*deviceClass, wanted.c_str())) {
        context.fail(desktop::SystemCallError::kAccessDenied);
        return {};
      }
    }
    return manager_.openFor(std::move(context), session_, application_, scopes_, payer_);
  }

  desktop::base::rpc::Handled rescan(RescanContext context) override {
    if (!allowed(kRescanScope, "rescan")) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      return {};
    }
    return manager_.rescan(std::move(context));
  }

  desktop::base::rpc::Handled prepareToStop(PrepareToStopContext context) override {
    if (!allowed(kSuspendScope, "prepareToStop")) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      return {};
    }
    return manager_.prepareToStop(std::move(context));
  }

  desktop::base::rpc::Handled suspend(SuspendContext context) override {
    if (!allowed(kSuspendScope, "suspend")) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      return {};
    }
    return manager_.suspend(std::move(context));
  }

private:
  // Whether the caller declared `scope`. A refusal is logged with what was asked for, since the
  // caller sees only kAccessDenied and the fix is a line in its manifest.
  bool allowed(std::string_view scope, const char *asked) const {
    if (std::find(scopes_.begin(), scopes_.end(), scope) != scopes_.end()) {
      return true;
    }

    desktop::base::logWarning("%s asked for %s without declaring devices:%.*s.",
                              application_.empty() ? "The Loader" : application_.c_str(), asked,
                              static_cast<int>(scope.size()), scope.data());
    return false;
  }

  Manager &manager_;
  const uint64_t session_;
  const std::string application_;
  const std::vector<std::string> scopes_;
  // The caller's process, which each driver it opens is given to charge the connection's memory
  // to. Null for the Loader's own opens.
  const std::shared_ptr<const desktop::base::Process> payer_;
};

// Called by the Loader when someone opens the name this process declares.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, Manager &manager)
      : executor_(executor), manager_(manager) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    std::vector<std::string> scopes;
    for (auto scope : context.params().getScopes()) {
      scopes.emplace_back(scope.cStr());
    }

    // Collected here, since this is the only place callers are added.
    std::erase_if(callers_, [](const Caller &caller) {
      return caller.server->finished() && caller.server->idle();
    });

    Caller caller;
    caller.registry = std::make_unique<CallerRegistry>(
        manager_, context.params().getSession(), context.params().getApplication().cStr(),
        std::move(scopes), desktop::base::Process(context.paramHandles.payer.take()));
    caller.server = std::make_unique<desktop::rpc::DeviceRegistry::Server>(
        executor_, context.paramHandles.client.take(), *caller.registry);
    caller.server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

private:
  // A caller's server and the view it serves, destroyed server first since it refers to the view.
  struct Caller {
    std::unique_ptr<CallerRegistry> registry;
    std::unique_ptr<desktop::rpc::DeviceRegistry::Server> server;
  };

  desktop::base::Executor &executor_;
  Manager &manager_;
  std::vector<Caller> callers_;
};

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();
  auto system = desktop::base::systemHandle();

  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  if (!system.isValid()) {
    desktop::base::logWarning("No system authority handle; cannot reach hardware.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  auto registryChannel = desktop::base::connectRegistry();
  Manager manager(executor, system, std::move(registryChannel));

  try {
    auto archive = mapRead(desktop::base::PagesetRef::bootArchive());
    desktop::BootArchive reader(archive.base, archive.size);
    if (!reader) {
      desktop::base::logError("Invalid boot archive: %s.",
                              desktop::bootArchiveStatusMessage(reader.status()));
      return 1;
    }

    manager.readManifests(reader);

    auto table = mapRead(desktop::base::PagesetRef::deviceTable());
    desktop::DeviceTable devices(table.base, table.size);
    if (!devices) {
      desktop::base::logError("Invalid device table: %s.",
                              desktop::deviceTableStatusMessage(devices.status()));
      return 1;
    }

    desktop::base::logInfo("The kernel found %u device(s).", devices.count());

    // Binding first and answering afterwards, on the one executor.
    //
    // The Loader is inside the open() that started this process and is waiting for the connect
    // below to be answered, so nothing can ask this manager anything until it is. Starting the
    // provider server only once the boot pass has finished is what makes the first caller's list()
    // see a machine that has been enumerated rather than one that is halfway through it.
    //
    // What the boot pass enumerates is what the archive's drivers claim, and no more: the volume
    // this manager exists to help mount is not mounted yet, so every other driver is a program the
    // Loader has nowhere to read. The Loader calls rescan() for the rest once it has one.
    ProviderImplementation answering(executor, manager);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);

    manager.enqueue(devices);
    if (auto software = desktop::base::commandLineOption("software")) {
      manager.enqueueSoftware(*software);
    }
    executor.spawn(manager.bootBind());
    executor.run();

    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not enumerate: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("The device manager's loop ended, which it should not have.");
  return 1;
}
