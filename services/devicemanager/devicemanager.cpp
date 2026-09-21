/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Device manager
 *   Desktop Device Manager
 **********************************************************/
#include "../loader/manifest.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system.h>
#include <base/system/debug.h>
#include <base/vmar.h>
#include <desktop/boot_archive.h>
#include <desktop/device_table.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
constexpr size_t kPageSize = 0x1000;

// The ceiling every device DMA pool is allocated under. See the allocation itself for why it is
// not the whole of memory; kernel/memory/init.cpp cuts its regions here for the same reason, so
// this bound is a choice of region rather than a search.
constexpr uintptr_t kDmaAddressLimit = 0x100000000;

// Where the Loader packs what every service declares, which is also where a driver declares the
// devices it drives. One directory and one schema, read here for the keys the Loader reads past.
constexpr std::string_view kPackageManifestDirectory = "/Desktop/Manifests/Packages";

// Where a program the archive carries is, which is what says whether a driver can be started before
// the system volume is mounted.
constexpr std::string_view kServicesDirectory = "/Desktop/Services";

// A blob mapped read-only, which is how both of the things this program reads arrive: neither is a
// file, because there is no filesystem, and both are pagesets the kernel hands to whoever asks.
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

  // Whether the boot archive carries this driver's program. It is the whole of what decides which
  // drivers the boot pass may offer a device to: a driver the archive does not carry cannot be
  // started before the system volume is mounted, because there is nowhere for the Loader to read it
  // from. Membership is therefore the policy, and there is no second place for it to be wrong --
  // putting a driver back in the archive is what puts it back in the boot pass.
  bool inArchive = false;

  // Whether this driver may say what is on its bus. Declared, like everything else a program may
  // do: publishing decides which physical addresses get minted into a pageset for somebody, so it
  // is not something a driver comes to hold by being a driver.
  bool bus = false;
  size_t dmaSize = loader::Declaration::kDefaultDmaSize;

  // Built the first time a device is offered to this driver, and kept afterwards: one channel
  // serves every device it takes, and opening the name again would start a second conversation with
  // a program that is already running.
  desktop::base::Channel channel;
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::DriverProvider::Client> provider;

  bool claims(std::string_view identifier) const {
    for (const auto &claimed : identifiers) {
      if (claimed == identifier) {
        return true;
      }
    }

    return false;
  }
};

// One device waiting to be matched.
//
// The kernel's table and a bus driver's children go into the same list and are matched by the same
// rule, which is the whole point of publishing: a driver cannot tell where the device it was handed
// came from, and nothing about matching changes when a bus is what found it.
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
  uint32_t messageRequester = 0xffffffffu;
  uint16_t pciSegment = 0;
  uint8_t pciStartBus = 0;
  std::shared_ptr<desktop::base::Channel> childTransport;

  // Which drivers this device has already been offered to, and whether one took it. A pass runs
  // twice -- once over what the archive carries and once over everything -- and an offer costs a
  // register pageset, an interrupt line and a quarter megabyte of contiguous memory whether it is
  // taken or declined. Remembering what was tried is what makes the second pass cost only what the
  // first one could not do.
  std::vector<size_t> tried;
  bool taken = false;
  bool removed = false;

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
  std::string deviceClass;

  // The service name of the driver that took it. Everything else about the device is still in the
  // queue entry deviceId names, so this is the one fact binding produces that was nowhere else.
  std::string driver;
  bool active = true;
  bool accepting = true;
  desktop::base::Channel provider;
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::DeviceProvider::Client> connect;
};
} // namespace

class Manager;

// One driver's conversation about one device.
//
// Publishing is refused unless the driver's manifest declared it a bus. What a bus publishes
// decides which physical addresses this manager will mint into a pageset for somebody else, so it
// is not something a driver comes to hold by being handed a device.
//
// Declared here and defined below Manager, because it is held by one and calls the other.
class DeviceChannel : public desktop::rpc::DeviceManager::Service {
public:
  DeviceChannel(Manager &manager, Pending device, bool bus, uint64_t publisher)
      : manager_(manager), device_(std::move(device)), bus_(bus), publisher_(publisher) {}

  desktop::base::rpc::Handled publish(PublishContext context) override;
  desktop::base::rpc::Handled enumerated(EnumeratedContext context) override;
  desktop::base::rpc::Handled region(RegionContext context) override;
  desktop::base::rpc::Handled messageInterrupt(MessageInterruptContext context) override;
  desktop::base::rpc::Handled remove(RemoveContext context) override;

private:
  Manager &manager_;
  Pending device_;
  bool bus_;
  uint64_t publisher_;
};

// The manager's end of one driver's conversation about one device.
//
// Built per bind, because the channel is the device: region needs no index into anything and
// publish needs no way to say which bus is speaking. Most of them are declined -- the virt board
// has thirty-two identical mmio slots and every virtio driver is offered every one of them -- so
// what happens to a conversation nobody wanted is not a detail. See Manager::collect.
//
// Declared in the order they may be destroyed in reverse: the server reads the channel and calls
// the object, so it has to be gone before either of them is.
struct Conversation {
  std::unique_ptr<DeviceChannel> device;
  desktop::base::Channel channel;
  std::unique_ptr<desktop::rpc::DeviceManager::Server> server;
};

// Matches the devices the kernel found against the drivers the archive declares, hands each device
// to the driver that claims it, and answers for what bound.
class Manager : public desktop::rpc::DeviceRegistry::Service {
public:
  // Out of line, because the members below hold a type that is not complete here.
  ~Manager();

  Manager(desktop::base::Executor &executor, desktop::SystemHandle system,
          desktop::ChannelHandle registry)
      : executor_(executor), bindingLock_(executor), system_(system),
        registryTransport_(executor, registry, desktop::rpc::ServiceRegistry::kInterfaceId),
        registry_(registryTransport_) {
    registryTransport_.start();
  }

  // What each driver manifest in the archive declares. A manifest that does not parse is reported
  // and skipped: one bad file should cost the devices it would have driven and not the machine.
  void readManifests(const desktop::BootArchive &archive) {
    for (const auto &payload : archive.filesIn(kPackageManifestDirectory)) {
      if ((payload.name.size() <= 5) || (payload.name.substr(payload.name.size() - 5) != ".json")) {
        continue;
      }

      loader::Declaration declaration;
      std::string error;
      if (!loader::parseManifest({static_cast<const char *>(payload.data), payload.size},
                                 declaration, error)) {
        desktop::base::logError("%.*s is not a manifest: %s.",
                                static_cast<int>(payload.path.size()), payload.path.data(),
                                error.c_str());
        continue;
      }

      // Every service declares a manifest and most are not drivers. What makes one a driver is
      // claiming devices, which is the key the Loader reads past.
      if (declaration.devices.empty()) {
        continue;
      }

      Driver driver;
      driver.service = declaration.services.front();
      driver.program = declaration.program;
      driver.deviceClass = declaration.deviceClass;
      driver.bus = declaration.bus;
      driver.dmaSize = declaration.dmaSize;
      driver.identifiers = std::move(declaration.devices);

      desktop::BootArchive::File image;
      driver.inArchive = archive.findIn(kServicesDirectory, driver.program, image);

      // Built and said in one call rather than printed in pieces. A log line is a line: what
      // several calls used to append to is now a string, because the parts of one line have to
      // reach the Logger together to arrive together.
      std::string drives;
      for (const auto &identifier : driver.identifiers) {
        drives += ' ';
        drives += identifier;
      }

      desktop::base::logInfo("%s drives%s as %s%s, %s.", driver.service.c_str(), drives.c_str(),
                             driver.deviceClass.c_str(), driver.bus ? ", and drives a bus" : "",
                             driver.inArchive ? "out of the boot archive"
                                              : "off the system volume");
      drivers_.push_back(std::move(driver));
    }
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
      }

      pending.id = nextDeviceId_++;
      queue_.push_back(std::move(pending));
    }
  }

  // Try matching drivers in device-identifier order. Index the pending list and reread it
  // because a bus can publish children while bind is suspended.
  // bootOnly excludes images unavailable until the system volume mounts. The later pass
  // includes them; Pending::tried prevents repeating earlier allocations and bind attempts.
  desktop::base::Async<size_t> bindPass(bool bootOnly) {
    // A rescan and a publication must not offer the same device to different drivers concurrently.
    // Publication handlers remain runnable while this pass awaits driver replies or enumeration.
    auto held = co_await bindingLock_.lock();
    size_t count = 0;
    size_t at = 0;
    bool firmwarePass = false;

    for (;;) {
      for (; at < queue_.size(); ++at) {
        // Copied out, because publishing during the awaits below can move the vector underneath
        // this.
        auto device = queue_[at];
        if (device.taken || device.removed) {
          continue;
        }

        const bool firmware = std::find(device.identifiers.begin(), device.identifiers.end(),
                                        "firmware:framebuffer") != device.identifiers.end();
        if (firmware != firmwarePass)
          continue;
        if (firmware && std::any_of(bound_.begin(), bound_.end(), [](const auto &bound) {
              return bound->active && bound->deviceClass == "display";
            }))
          continue;

        auto taken = false;

        for (const auto &identifier : device.identifiers) {
          for (size_t which = 0; !taken && (which < drivers_.size()); ++which) {
            auto &driver = drivers_[which];
            if (!driver.claims(identifier)) {
              continue;
            }

            if (!firmware && driver.deviceClass == "display" &&
                std::any_of(queue_.begin(), queue_.end(), [](const auto &pending) {
                  return pending.taken && pending.framebuffer.width;
                }))
              continue;

            if (bootOnly && !driver.inArchive) {
              continue;
            }

            if (device.wasOffered(which)) {
              continue;
            }

            device.tried.push_back(which);
            queue_[at].tried.push_back(which);

            // Opened once per driver, not once per device. The Loader starts the program if it is
            // not running, which is the whole of how a driver comes to exist.
            if (!driver.provider) {
              auto request = registry_.openRequest();
              request.setName(driver.service);

              auto response = co_await request.send();
              if (!response.ok()) {
                desktop::base::logError("Opening %s failed with %ld.", driver.service.c_str(),
                                        static_cast<long>(response.status()));
                continue;
              }

              driver.channel =
                  desktop::base::Channel(desktop::base::ChannelRef(response.handles.service));
              driver.transport = std::make_unique<desktop::base::rpc::Client>(
                  executor_, driver.channel.handle(), desktop::rpc::DriverProvider::kInterfaceId);
              driver.provider =
                  std::make_unique<desktop::rpc::DriverProvider::Client>(*driver.transport);
              driver.transport->start();
            }

            // Everything the driver will be given, made before anything is said to it. A device
            // whose registers or interrupt cannot be minted is one this manager cannot offer, which
            // is reported against the device rather than left to look like a driver that refused
            // it.
            desktop::base::Pageset registers;
            desktop::base::Interrupt line;
            desktop::base::Pageset dma;
            desktop::base::Channel manager;
            desktop::base::Channel childTransport;
            uint64_t offset = 0;
            uintptr_t dmaAddress = 0;

            try {
              // A pageset begins on a page and a device does not have to. The virt board packs
              // eight virtio-mmio transports into one page, so seven of every eight begin part way
              // through one, and a driver handed a pageset and no offset would be reading the
              // registers of whichever transport shares its page.
              if (!device.registers.empty() && device.registers[0].size) {
                auto address = device.registers[0].address;
                auto page = address & ~uint64_t{kPageSize - 1};
                offset = address - page;
                registers = desktop::base::PagesetRef::createPhysical(
                    system_, static_cast<uintptr_t>(page),
                    static_cast<size_t>(offset + device.registers[0].size));
              }

              if (device.hasInterrupt) {
                line = desktop::base::InterruptRef::create(system_, device.interruptNumber,
                                                           device.interruptFlags);
              }

              if (driver.dmaSize) {
                // Below four gigabytes, because a device that addresses only thirty-two bits
                // cannot be told where its pool is otherwise, and nothing here knows which
                // devices those are: a controller's addressing width is read out of its own
                // registers long after this, by a driver that has already been handed the
                // memory. A pool is at most four megabytes and there are a handful of them, so
                // bounding every one costs less than the first truncated transfer would.
                //
                // Unbounded if that fails, for a board whose RAM is all above four gigabytes.
                // A driver that then cannot address its pool refuses to bind and says so.
                try {
                  dma = desktop::base::PagesetRef::createContiguous(system_, driver.dmaSize,
                                                                    kDmaAddressLimit, dmaAddress);
                } catch (const std::exception &) {
                  dma = desktop::base::PagesetRef::createContiguous(system_, driver.dmaSize, 0,
                                                                    dmaAddress);
                }
              }

              if (device.childTransport) {
                childTransport = device.childTransport->duplicate(desktop::ChannelRights::kAll);
              }
            } catch (const std::exception &thrown) {
              desktop::base::logError("%s could not be prepared: %s.", device.name.c_str(),
                                      thrown.what());
              continue;
            }

            // Every driver gets one: it is how a device with more than one register window reaches
            // the rest of them, which a PCI function always has. Only a bus declared as one may
            // publish on it, which the channel itself refuses.
            manager = openDeviceChannel(device, driver.bus);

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

            auto names =
                description.initIdentifiers(static_cast<unsigned>(device.identifiers.size()));
            for (unsigned i = 0; i < device.identifiers.size(); ++i) {
              names.set(i, capnp::Text::Reader(device.identifiers[i].data(),
                                               device.identifiers[i].size()));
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
            description.setInterruptNumber(device.hasInterrupt ? device.interruptNumber : 0);
            description.setDmaAddress(dmaAddress);
            description.setDmaSize(driver.dmaSize);
            description.setPciSegment(device.pciSegment);
            description.setPciStartBus(device.pciStartBus);

            request.handles.registers = registers.handle();
            request.handles.interrupt = line.handle();
            request.handles.dma = dma.handle();
            request.handles.manager = manager.handle();
            request.handles.transport = childTransport.handle();

            // Count before the request: a driver may report enumeration complete before this
            // coroutine resumes from its successful bind response.
            if (driver.bus) {
              ++enumerating_;
            }

            // And before a display driver is asked to take anything, because the kernel has been
            // drawing its own diagnostics into the firmware's framebuffer since boot and the two
            // must not share a scanout. This is the one place that knows a display is changing
            // hands. A panic still draws; see common-include/base/system/debug.h.
            if (driver.deviceClass == "display") {
              desktop::base::debugConsoleRelease();
            }

            desktop::base::logDebug("Binding %s to %s.", driver.service.c_str(),
                                    device.name.c_str());
            auto response = co_await request.send();
            if (!response.ok()) {
              if (driver.bus) {
                busFinished();
              }

              // A decline is the ordinary answer, not a failure: every virtio-mmio transport on the
              // virt board carries the same compatible string and most of the slots are empty.
              if (response.status() != desktop::SystemCallError::kNotFound) {
                desktop::base::logDebug("%s would not take %s: %ld.", driver.service.c_str(),
                                        device.name.c_str(), static_cast<long>(response.status()));
              }

              // Left to the wrappers, which covers both cases: what was written is the driver's and
              // closing it here is answered rather than fatal, and what was not written is still
              // here and has to go.
              continue;
            }

            // Written, so they are the driver's now.
            registers.release();
            line.release();
            dma.release();
            manager.release();
            childTransport.release();

            auto bound = std::make_unique<Bound>();
            bound->deviceId = device.id;
            bound->deviceClass = driver.deviceClass;
            bound->driver = driver.service;
            bound->name =
                driver.deviceClass + "/" + std::to_string(nextClassIndex_[driver.deviceClass]++);
            bound->provider =
                desktop::base::Channel(desktop::base::ChannelRef(response.handles.provider));
            bound->transport = std::make_unique<desktop::base::rpc::Client>(
                executor_, bound->provider.handle(), desktop::rpc::DeviceProvider::kInterfaceId);
            bound->connect =
                std::make_unique<desktop::rpc::DeviceProvider::Client>(*bound->transport);
            bound->transport->start();

            // The pool's address with it, because the bound it is allocated under is only
            // observable here: a machine whose memory all sits below four gigabytes satisfies it
            // by accident, so the one boot that checks the bound is one with memory above that.
            desktop::base::logDebug("%s took %s as %s, DMA at %llx.", driver.service.c_str(),
                                    device.name.c_str(), bound->name.c_str(),
                                    static_cast<unsigned long long>(dmaAddress));

            if (queue_[at].removed) {
              bound->active = false;
              bound->accepting = false;
            }

            bound_.push_back(std::move(bound));
            queue_[at].taken = true;
            taken = true;
            ++count;

            if (queue_[at].removed) {
              executor_.spawn(detachAfterCrossedBind(*bound_.back()));
            } else {
              membershipChanged();
            }
          }

          if (taken) {
            break;
          }
        }
      }

      // The end of the list is not the end of the machine while a bus is still enumerating. A bus
      // answers the bind that gave it its bus before it publishes anything, so its children arrive
      // after this walk has gone past it -- and on the PC every disk is one of those children. So
      // wait for the buses to say they are finished, and then walk what they added.
      //
      // It terminates because a device is bound once and there are finitely many of them: a bus
      // behind a bus raises the count again on the walk that follows the one in front of it saying
      // it is finished, and that walk is over children that bus had not published before.
      if (!enumerating_) {
        if (!bootOnly && !firmwarePass) {
          firmwarePass = true;
          at = 0;
          continue;
        }
        break;
      }

      auto signal = desktop::base::Channel::create();
      enumerationWaiters_.push_back(std::move(signal.first));
      desktop::base::logDebug("Waiting for %zu bus enumeration(s).", enumerating_);
      (void)co_await desktop::base::Awaitable(executor_, signal.second.handle());
    }

    co_return count;
  }

  // The pass the archive's drivers get, and the end of the first of the two turns main takes on
  // this executor. Everything below binding is answering, and nothing may be answered until the
  // boot pass is done -- the Loader is inside the open() that started this process and is waiting
  // on the connect, so holding that reply is what makes the first caller's list() see a machine
  // that has been enumerated rather than one halfway through it.
  desktop::base::Task bootBind() {
    auto bound = co_await bindPass(true);

    desktop::base::logInfo("%llu device(s) bound out of %llu found in the boot pass.",
                           static_cast<unsigned long long>(bound),
                           static_cast<unsigned long long>(queue_.size()));

    bootComplete_ = true;
    executor_.stop();
    co_return;
  }

  // What a bus driver says back: here is something on my bus.
  //
  // It joins the same list everything else is on, so it is matched against the same manifests by
  // the same rule -- and because the loop above walks that list by index, a device published while
  // it is running is picked up on a later turn without anything having to notice.
  // A window of a device, minted on demand. bind carries the first; this is how a driver reaches
  // the rest, which for a PCI function is every base address register it has.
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
      context.handles.pages = pageset.release();
    } catch (const std::exception &thrown) {
      desktop::base::logError(
          "%s's window %u at %llx+%llu could not be minted: %s.", device.name.c_str(), index,
          static_cast<unsigned long long>(device.registers[index].address),
          static_cast<unsigned long long>(device.registers[index].size), thrown.what());
      context.fail(desktop::SystemCallError::kAccess);
      co_return;
    }

    context.reply();
    co_return;
  }

  // A line for a device that raises its interrupt by writing one. The manager holds the authority
  // to allocate a vector; the driver holds the registers to program with it, and neither can do the
  // other's half.
  desktop::base::rpc::Handled
  messageInterruptFor(const Pending &device,
                      desktop::rpc::DeviceManager::MessageInterruptContext context) {
    uint64_t address = 0;
    uint32_t data = 0;

    try {
      auto line = desktop::base::InterruptRef::createMessage(system_, device.messageRequester,
                                                             address, data);
      context.results().setAddress(address);
      context.results().setData(data);
      context.handles.interrupt = line.release();
    } catch (const std::exception &thrown) {
      desktop::base::logError("A message interrupt could not be allocated: %s.", thrown.what());
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }

    context.reply();
    co_return;
  }

  // What a bus driver says back: here is something on my bus.
  //
  // It joins the same list everything else is on, so it is matched against the same manifests by
  // the same rule -- and because the loop above walks that list by index, a device published while
  // it is running is picked up on a later turn without anything having to notice.
  uint64_t add(Pending device, uint64_t publisher) {
    device.id = nextDeviceId_++;
    device.publisher = publisher;
    auto id = device.id;

    std::string identifiers;
    for (const auto &identifier : device.identifiers) {
      identifiers += ' ';
      identifiers += identifier;
    }

    desktop::base::logInfo("A bus published %s:%s.", device.name.c_str(), identifiers.c_str());
    queue_.push_back(std::move(device));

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
      context.fail(desktop::SystemCallError::kAccess);
      co_return;
    }

    if (queue_[pendingIndex].removed) {
      context.reply();
      co_return;
    }

    queue_[pendingIndex].removed = true;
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

    queue_[pendingIndex].childTransport.reset();
    context.reply();
    co_return;
  }

  // A bus saying it has published everything on it, which is what releases a pass waiting for one.
  void busFinished() {
    if (enumerating_) {
      --enumerating_;
    }

    // Closing the manager's ends is what wakes the pass. Whether it was the last bus is the pass's
    // question to ask when it runs again, not this one's to answer twice.
    if (!enumerating_) {
      enumerationWaiters_.clear();
    }
  }

  // The manager's end of one driver's conversation about one device, built per bind so that the
  // channel is the device: region needs no index into anything and publish needs no way to say
  // which bus is speaking.
  desktop::base::Channel openDeviceChannel(const Pending &device, bool bus);

  desktop::base::rpc::Handled list(ListContext context) override {
    std::string wanted = context.params().getClass().cStr();

    std::vector<const Bound *> matched;
    for (const auto &device : bound_) {
      if (device->active && (wanted.empty() || (device->deviceClass == wanted))) {
        matched.push_back(device.get());
      }
    }

    auto names = context.results().initDevices(static_cast<unsigned>(matched.size()));
    for (unsigned i = 0; i < matched.size(); ++i) {
      names.set(i, matched[i]->name.c_str());
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled describe(DescribeContext context) override {
    std::string wanted = context.params().getClass().cStr();

    std::vector<const Bound *> matched;
    for (const auto &device : bound_) {
      if (device->active && (wanted.empty() || (device->deviceClass == wanted))) {
        matched.push_back(device.get());
      }
    }

    auto listed = context.results().initDevices(static_cast<unsigned>(matched.size()));
    for (unsigned i = 0; i < matched.size(); ++i) {
      const auto &bound = *matched[i];
      listed[i].setName(bound.name.c_str());
      listed[i].setClass(bound.deviceClass.c_str());
      listed[i].setDriver(bound.driver.c_str());

      // The rest is still in the queue entry the binding came from, found by identity rather than
      // copied onto the binding: the queue keeps removed entries, so an identity that was ever
      // bound still resolves.
      const Pending *found = nullptr;
      for (const auto &pending : queue_) {
        if (pending.id == bound.deviceId) {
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

      // The first window, which is the one a driver is handed. A device published by a bus rather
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
    std::string wanted = context.params().getName().cStr();

    Bound *device = nullptr;
    for (auto &candidate : bound_) {
      if (candidate->active && candidate->accepting && (candidate->name == wanted)) {
        device = candidate.get();
        break;
      }
    }

    if (!device) {
      desktop::base::logDebug("Nothing answers to the device name %s.", wanted.c_str());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    auto pair = desktop::base::Channel::create();

    // The driver is told rather than listening, exactly as a service is. Awaiting the reply is what
    // makes this mean the driver took the caller, rather than that a message was written at
    // something which may never read it.
    auto request = device->connect->connectRequest();
    request.handles.client = pair.second.handle();

    auto response = co_await request.send();
    if (!response.ok()) {
      desktop::base::logWarning("%s would not take a caller: %ld.", device->name.c_str(),
                                static_cast<long>(response.status()));
      context.fail(response.status());
      co_return;
    }

    pair.second.release();
    context.handles.device = pair.first.release();
    context.reply();
    co_return;
  }

  // The rest of the machine, once there is a volume to read drivers off.
  //
  // The same pass the boot one was, with the archive filter lifted. Nothing here decides when it is
  // the right moment -- the Loader knows, because it is the Loader that mounted the volume and
  // adopted the catalog, and this is what it says when it has.
  desktop::base::rpc::Handled rescan(RescanContext context) override {
    auto added = co_await bindPass(false);

    desktop::base::logInfo("The rescan bound %llu more, so %llu of %llu device(s) are bound.",
                           static_cast<unsigned long long>(added),
                           static_cast<unsigned long long>(bound_.size()),
                           static_cast<unsigned long long>(queue_.size()));

    context.results().setBound(static_cast<unsigned>(bound_.size()));
    context.reply();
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

    std::vector<const Bound *> matched;
    for (const auto &device : bound_) {
      if (device->active && (wanted.empty() || (device->deviceClass == wanted))) {
        matched.push_back(device.get());
      }
    }

    context.results().setGeneration(generation_);
    auto names = context.results().initDevices(static_cast<unsigned>(matched.size()));
    for (unsigned i = 0; i < matched.size(); ++i) {
      names.set(i, matched[i]->name.c_str());
    }

    context.reply();
    co_return;
  }

private:
  desktop::base::Task bindPublished() {
    (void)co_await bindPass(false);
    bindScheduled_ = false;
    co_return;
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

    device.connect.reset();
    device.transport.reset();
    device.provider = {};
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

  // Collect connections whose receive loops finished, including declined binds and exited
  // drivers. Do not destroy a server merely because stop() was requested: its detached loop
  // may still be queued. Device-channel handlers complete without suspending.
  void collect() {
    std::erase_if(conversations_, [](const std::unique_ptr<Conversation> &conversation) {
      return conversation->server->finished();
    });
  }

  desktop::base::Executor &executor_;
  desktop::base::AsyncMutex bindingLock_;
  desktop::SystemHandle system_;
  desktop::base::rpc::Client registryTransport_;
  desktop::rpc::ServiceRegistry::Client registry_;
  std::vector<Driver> drivers_;
  std::vector<Pending> queue_;
  // Held indirectly so that a Bound * survives an await across which the vector may grow: open()
  // holds one over the connect it sends, and a later binding pass appends while it is suspended.
  std::vector<std::unique_ptr<Bound>> bound_;
  // The manager's end of every conversation it has open with a driver about a device. One vector
  // rather than three, because the three parts are one lifetime: the server reads the channel and
  // calls the object, so they have to go together and in that order, which is what the declaration
  // order of Conversation says.
  std::vector<std::unique_ptr<Conversation>> conversations_;
  std::unordered_map<std::string, uint64_t> nextClassIndex_;
  uint64_t nextDeviceId_ = 1;
  uint64_t nextPublisherId_ = 1;
  uint64_t generation_ = 1;
  std::vector<desktop::base::Channel> membershipWaiters_;
  bool bootComplete_ = false;
  bool bindScheduled_ = false;

  // The buses this pass has bound that have not yet said they published everything on them, and the
  // ends whose closing wakes a pass waiting for the last of them.
  size_t enumerating_ = 0;
  std::vector<desktop::base::Channel> enumerationWaiters_;
};

desktop::base::rpc::Handled DeviceChannel::publish(PublishContext context) {
  if (!bus_) {
    desktop::base::logError("%s is not a bus and may not publish.", device_.name.c_str());
    context.fail(desktop::SystemCallError::kAccess);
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

  for (auto range : context.params().getPorts()) {
    published.ports.push_back({range.getBase(), range.getCount()});
  }

  published.messageRequester = context.params().getMessageRequester();
  published.pciSegment = context.params().getPciSegment();
  published.pciStartBus = context.params().getPciStartBus();
  if (context.paramHandles.transport.isValid()) {
    published.childTransport = std::make_shared<desktop::base::Channel>(
        desktop::base::ChannelRef(context.paramHandles.transport));
  }

  auto id = manager_.add(std::move(published), publisher_);
  context.results().setDeviceId(id);
  context.reply();
  co_return;
}

desktop::base::rpc::Handled DeviceChannel::enumerated(EnumeratedContext context) {
  if (!bus_) {
    desktop::base::logError("%s is not a bus and has nothing to have enumerated.",
                            device_.name.c_str());
    context.fail(desktop::SystemCallError::kAccess);
    co_return;
  }

  desktop::base::logDebug("%s has published everything on it.", device_.name.c_str());
  manager_.busFinished();
  context.reply();
  co_return;
}

desktop::base::rpc::Handled DeviceChannel::region(RegionContext context) {
  // Read before the context is handed on, because the order the two arguments are evaluated in is
  // nobody's to rely on.
  auto index = context.params().getIndex();
  return manager_.regionOf(device_, index, std::move(context));
}

desktop::base::rpc::Handled DeviceChannel::messageInterrupt(MessageInterruptContext context) {
  return manager_.messageInterruptFor(device_, std::move(context));
}

desktop::base::rpc::Handled DeviceChannel::remove(RemoveContext context) {
  auto id = context.params().getDeviceId();
  return manager_.removeFrom(bus_ ? publisher_ : 0, id, std::move(context));
}

Manager::~Manager() = default;

desktop::base::Channel Manager::openDeviceChannel(const Pending &device, bool bus) {
  // Before one is added, so that what an offer reclaims is what the offer before it left behind.
  // Nothing else grows this list, so collecting here is what bounds it -- and it happens whether or
  // not this offer is taken, a declined one being just as much a moment the manager was asked for a
  // channel.
  collect();

  auto pair = desktop::base::Channel::create();

  auto conversation = std::make_unique<Conversation>();
  auto publisher = bus ? nextPublisherId_++ : 0;
  conversation->device = std::make_unique<DeviceChannel>(*this, device, bus, publisher);
  conversation->server = std::make_unique<desktop::rpc::DeviceManager::Server>(
      executor_, pair.first.handle(), *conversation->device);
  conversation->server->start();

  // Kept, because the server reads that channel from a coroutine that outlives the bind it was made
  // for. Letting the caller's local close it would close this end before the driver had said
  // anything on it.
  conversation->channel = std::move(pair.first);

  conversations_.push_back(std::move(conversation));
  return std::move(pair.second);
}

// What the Loader says to this process when somebody opened the name it declared.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, Manager &manager)
      : executor_(executor), manager_(manager) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto channel = context.paramHandles.client;
    auto server =
        std::make_unique<desktop::rpc::DeviceRegistry::Server>(executor_, channel, manager_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  Manager &manager_;
  std::vector<std::unique_ptr<desktop::rpc::DeviceRegistry::Server>> callers_;
};

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();
  auto system = desktop::base::systemHandle();

  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  if (!system.isValid()) {
    desktop::base::logWarning("Granted no system authority, so no hardware can be reached.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  Manager manager(executor, system, bootstrap);

  try {
    auto archive = mapRead(desktop::base::PagesetRef::bootArchive());
    desktop::BootArchive reader(archive.base, archive.size);
    if (!reader) {
      desktop::base::logError("The boot archive is not one: %s.",
                              desktop::bootArchiveStatusMessage(reader.status()));
      return 1;
    }

    manager.readManifests(reader);

    auto table = mapRead(desktop::base::PagesetRef::deviceTable());
    desktop::DeviceTable devices(table.base, table.size);
    if (!devices) {
      desktop::base::logError("The device table is not one: %s.",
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
    desktop::rpc::Provider::Server server(executor, provider, answering);

    manager.enqueue(devices);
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
