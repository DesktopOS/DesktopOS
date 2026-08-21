/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Device manager
 *   Desktop Device Manager
 **********************************************************/
#include "../loader/manifest.h"

#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system.h>
#include <base/vmar.h>
#include <desktop/boot_archive.h>
#include <desktop/device_table.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stdio.h>
#include <string>
#include <vector>

namespace {
constexpr size_t kPageSize = 0x1000;

// Where the Loader packs what every service declares, which is also where a driver declares the
// devices it drives. One directory and one schema, read here for the keys the Loader reads past.
constexpr std::string_view kPackageManifestDirectory = "/Desktop/Manifests/Packages";

// What each device gets to talk to itself with. A split virtqueue of a hundred and twenty-eight
// descriptors is a little over three kilobytes across its three regions, so this is room for
// several and is the smallest amount worth handing out.
//
// One pool per device, minted at bind time, because that is what keeps a driver's fast path free of
// round trips while leaving it holding no authority to make memory of its own. A driver that needs
// to grow one asks over its device channel, which is a method to add when something needs it.
constexpr size_t kDmaPoolSize = 4 * kPageSize;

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
  std::string deviceClass;
  std::vector<std::string> identifiers;

  // Whether this driver may say what is on its bus. Declared, like everything else a program may
  // do: publishing decides which physical addresses get minted into a pageset for somebody, so it
  // is not something a driver comes to hold by being a driver.
  bool bus = false;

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
  uint32_t node = desktop::DeviceTable::kNoNode;
  std::string name;
  std::vector<std::string> identifiers;
  std::vector<desktop::DeviceRegister> registers;
  uint32_t interruptNumber = 0;
  uint32_t interruptFlags = 0;
  bool hasInterrupt = false;
};

// One device a driver took, and the channel callers reach it through.
struct Bound {
  std::string name;
  std::string deviceClass;
  desktop::base::Channel provider;
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::DeviceProvider::Client> connect;
};
} // namespace

// Matches the devices the kernel found against the drivers the archive declares, hands each device
// to the driver that claims it, and answers for what bound.
class Manager : public desktop::rpc::DeviceRegistry::Service,
                public desktop::rpc::DeviceManager::Service {
public:
  Manager(desktop::base::Executor &executor, desktop::SystemHandle system,
          desktop::ChannelHandle registry)
      : executor_(executor), system_(system),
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
      if (!loader::parseManifest(static_cast<const char *>(payload.data), declaration, error)) {
        printf("%.*s is not a manifest: %s.\n", static_cast<int>(payload.path.size()),
               payload.path.data(), error.c_str());
        continue;
      }

      // Every service declares a manifest and most are not drivers. What makes one a driver is
      // claiming devices, which is the key the Loader reads past.
      if (declaration.devices.empty()) {
        continue;
      }

      Driver driver;
      driver.service = declaration.services.front();
      driver.deviceClass = declaration.deviceClass;
      driver.bus = declaration.bus;
      driver.identifiers = std::move(declaration.devices);

      printf("%s drives", driver.service.c_str());
      for (const auto &identifier : driver.identifiers) {
        printf(" %s", identifier.c_str());
      }

      printf(" as %s%s.\n", driver.deviceClass.c_str(), driver.bus ? ", and drives a bus" : "");
      drivers_.push_back(std::move(driver));
    }
  }

  // Everything the kernel found, as the work list matching walks.
  void enqueue(const desktop::DeviceTable &table) {
    for (auto device : table) {
      Pending pending;
      pending.node = device.index;
      pending.name = std::string(device.name);

      for (auto identifier : device.identifiers) {
        pending.identifiers.emplace_back(identifier);
      }

      for (uint32_t i = 0; i < device.registerCount; ++i) {
        pending.registers.push_back(device.registers[i]);
      }

      if (device.interruptCount) {
        pending.hasInterrupt = true;
        pending.interruptNumber = device.interrupts[0].number;
        pending.interruptFlags = device.interrupts[0].flags;
      }

      queue_.push_back(std::move(pending));
    }
  }

  // Every device on the list, offered to the drivers that claim it.
  //
  // Identifiers are walked in the order the device lists them, which the firmware already ordered
  // most specific first, and the first driver that takes one decides. So there is no score and no
  // priority anywhere: a device that says what particular thing it is before it says what kind of
  // thing it is gets the particular driver when one exists.
  //
  // The list grows while this walks it. A bus driver publishes its children from inside the bind
  // that gave it its bus, so the loop is over an index rather than an iterator and re-reads the
  // vector every turn -- and a bus behind a bus is nothing special, because its children land on
  // the same list as everything else.
  //
  // One coroutine rather than a call per device, because every step of an offer waits for a reply
  // and Task cannot carry one back.
  desktop::base::Task bind() {
    for (size_t at = 0; at < queue_.size(); ++at) {
      // Copied out, because publishing during the awaits below can move the vector underneath this.
      auto device = queue_[at];
      auto taken = false;

      for (const auto &identifier : device.identifiers) {
        for (size_t which = 0; !taken && (which < drivers_.size()); ++which) {
          auto &driver = drivers_[which];
          if (!driver.claims(identifier)) {
            continue;
          }

          // Opened once per driver, not once per device. The Loader starts the program if it is not
          // running, which is the whole of how a driver comes to exist.
          if (!driver.provider) {
            auto request = registry_.openRequest();
            request.setName(driver.service);

            auto response = co_await request.send();
            if (!response.ok()) {
              printf("Opening %s failed with %ld.\n", driver.service.c_str(),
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

          // Everything the driver will be given, made before anything is said to it. A device whose
          // registers or interrupt cannot be minted is one this manager cannot offer, which is
          // reported against the device rather than left to look like a driver that refused it.
          desktop::base::Pageset registers;
          desktop::base::Interrupt line;
          desktop::base::Pageset dma;
          desktop::base::Channel manager;
          uint64_t offset = 0;
          uintptr_t dmaAddress = 0;

          try {
            // A pageset begins on a page and a device does not have to. The virt board packs eight
            // virtio-mmio transports into one page, so seven of every eight begin part way through
            // one, and a driver handed a pageset and no offset would be reading the registers of
            // whichever transport shares its page.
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

            dma = desktop::base::PagesetRef::createContiguous(system_, kDmaPoolSize, 0, dmaAddress);
          } catch (const std::exception &thrown) {
            printf("%s could not be prepared: %s.\n", device.name.c_str(), thrown.what());
            continue;
          }

          // A bus driver is given a way to say what is on its bus. Nothing else is: publishing
          // decides which physical addresses this manager will mint for somebody, and a driver that
          // was not declared a bus has no channel to say anything on.
          desktop::base::ChannelPair told;
          if (driver.bus) {
            told = desktop::base::Channel::create();
            manager = std::move(told.first);

            managers_.push_back(std::make_unique<desktop::rpc::DeviceManager::Server>(
                executor_, manager.handle(), *this));
            managers_.back()->start();

            // Kept, because the server reads that channel from a coroutine that outlives this turn
            // of the loop. Letting the local close it at the end of the iteration would close the
            // manager's end of the conversation before the bus had said anything on it.
            managerChannels_.push_back(std::move(manager));
          }

          auto request = driver.provider->bindRequest();
          auto description = request.initDevice();
          description.setNode(device.node);
          description.setName(capnp::Text::Reader(device.name.data(), device.name.size()));

          auto names =
              description.initIdentifiers(static_cast<unsigned>(device.identifiers.size()));
          for (unsigned i = 0; i < device.identifiers.size(); ++i) {
            names.set(
                i, capnp::Text::Reader(device.identifiers[i].data(), device.identifiers[i].size()));
          }

          if (!device.registers.empty()) {
            description.setRegisterAddress(device.registers[0].address);
            description.setRegisterSize(device.registers[0].size);
          }

          description.setRegisterOffset(offset);
          description.setInterruptNumber(device.hasInterrupt ? device.interruptNumber : 0);
          description.setDmaAddress(dmaAddress);
          description.setDmaSize(kDmaPoolSize);

          request.handles.registers = registers.handle();
          request.handles.interrupt = line.handle();
          request.handles.dma = dma.handle();
          request.handles.manager = told.second.handle();

          auto response = co_await request.send();
          if (!response.ok()) {
            // A decline is the ordinary answer, not a failure: every virtio-mmio transport on the
            // virt board carries the same compatible string and most of the slots are empty.
            if (response.status() != desktop::SystemCallError::kNotFound) {
              printf("%s would not take %s: %ld.\n", driver.service.c_str(), device.name.c_str(),
                     static_cast<long>(response.status()));
            }

            // Left to the wrappers, which covers both cases: what was written is the driver's and
            // closing it here is answered rather than fatal, and what was not written is still here
            // and has to go.
            continue;
          }

          // Written, so they are the driver's now.
          registers.release();
          line.release();
          dma.release();
          told.second.release();

          Bound bound;
          bound.deviceClass = driver.deviceClass;
          bound.name = driver.deviceClass + "/" + std::to_string(indexIn(driver.deviceClass));
          bound.provider =
              desktop::base::Channel(desktop::base::ChannelRef(response.handles.provider));
          bound.transport = std::make_unique<desktop::base::rpc::Client>(
              executor_, bound.provider.handle(), desktop::rpc::DeviceProvider::kInterfaceId);
          bound.connect = std::make_unique<desktop::rpc::DeviceProvider::Client>(*bound.transport);
          bound.transport->start();

          printf("%s took %s as %s.\n", driver.service.c_str(), device.name.c_str(),
                 bound.name.c_str());

          bound_.push_back(std::move(bound));
          taken = true;
        }

        if (taken) {
          break;
        }
      }
    }

    printf("%llu device(s) bound out of %llu found.\n",
           static_cast<unsigned long long>(bound_.size()),
           static_cast<unsigned long long>(queue_.size()));

    // Ends the first of the two turns main takes on this executor. Everything below binding is
    // answering, and nothing may be answered until binding is done.
    executor_.stop();
    co_return;
  }

  // What a bus driver says back: here is something on my bus.
  //
  // It joins the same list everything else is on, so it is matched against the same manifests by
  // the same rule -- and because the loop above walks that list by index, a device published while
  // it is running is picked up on a later turn without anything having to notice.
  desktop::base::rpc::Handled publish(PublishContext context) override {
    Pending pending;
    pending.node = context.params().getParent();
    pending.name = context.params().getName().cStr();

    for (auto identifier : context.params().getIdentifiers()) {
      pending.identifiers.emplace_back(identifier.cStr());
    }

    for (auto region : context.params().getRegisters()) {
      pending.registers.push_back({region.getAddress(), region.getSize()});
    }

    auto number = context.params().getInterruptNumber();
    if (number) {
      pending.hasInterrupt = true;
      pending.interruptNumber = number;
      pending.interruptFlags = context.params().getInterruptFlags();
    }

    printf("A bus published %s:", pending.name.c_str());
    for (const auto &identifier : pending.identifiers) {
      printf(" %s", identifier.c_str());
    }

    printf(".\n");
    queue_.push_back(std::move(pending));

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled list(ListContext context) override {
    std::string wanted = context.params().getClass().cStr();

    std::vector<const Bound *> matched;
    for (const auto &device : bound_) {
      if (wanted.empty() || (device.deviceClass == wanted)) {
        matched.push_back(&device);
      }
    }

    auto names = context.results().initDevices(static_cast<unsigned>(matched.size()));
    for (unsigned i = 0; i < matched.size(); ++i) {
      names.set(i, matched[i]->name.c_str());
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled open(OpenContext context) override {
    std::string wanted = context.params().getName().cStr();

    Bound *device = nullptr;
    for (auto &candidate : bound_) {
      if (candidate.name == wanted) {
        device = &candidate;
        break;
      }
    }

    if (!device) {
      printf("Nothing answers to the device name %s.\n", wanted.c_str());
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
      printf("%s would not take a caller: %ld.\n", device->name.c_str(),
             static_cast<long>(response.status()));
      context.fail(response.status());
      co_return;
    }

    pair.second.release();
    context.handles.device = pair.first.release();
    context.reply();
    co_return;
  }

private:
  size_t indexIn(const std::string &deviceClass) const {
    size_t count = 0;
    for (const auto &device : bound_) {
      if (device.deviceClass == deviceClass) {
        ++count;
      }
    }

    return count;
  }

  desktop::base::Executor &executor_;
  desktop::SystemHandle system_;
  desktop::base::rpc::Client registryTransport_;
  desktop::rpc::ServiceRegistry::Client registry_;
  std::vector<Driver> drivers_;
  std::vector<Pending> queue_;
  std::vector<Bound> bound_;
  std::vector<std::unique_ptr<desktop::rpc::DeviceManager::Server>> managers_;
  std::vector<desktop::base::Channel> managerChannels_;
};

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
  printf("%s is running.\n", argv[0]);

  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();
  auto system = desktop::base::systemHandle();

  if (!provider.isValid() || !bootstrap.isValid()) {
    printf("%s was not started as a service and has nothing to answer.\n", argv[0]);
    return 1;
  }

  if (!system.isValid()) {
    printf("%s was granted no system authority and can reach no hardware.\n", argv[0]);
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    printf("%s has no port to run on.\n", argv[0]);
    return 1;
  }

  Manager manager(executor, system, bootstrap);

  try {
    auto archive = mapRead(desktop::base::PagesetRef::bootArchive());
    desktop::BootArchive reader(archive.base, archive.size);
    if (!reader) {
      printf("The boot archive is not one: %s.\n",
             desktop::bootArchiveStatusMessage(reader.status()));
      return 1;
    }

    manager.readManifests(reader);

    auto table = mapRead(desktop::base::PagesetRef::deviceTable());
    desktop::DeviceTable devices(table.base, table.size);
    if (!devices) {
      printf("The device table is not one: %s.\n",
             desktop::deviceTableStatusMessage(devices.status()));
      return 1;
    }

    printf("The kernel found %u device(s).\n", devices.count());

    // Binding first and answering afterwards, on the one executor.
    //
    // The Loader is inside the open() that started this process and is waiting for the connect
    // below to be answered, so nothing can ask this manager anything until it is. Starting the
    // provider server only once binding has finished is what makes the first caller's list() see a
    // machine that has been enumerated rather than one that is halfway through it.
    ProviderImplementation answering(executor, manager);
    desktop::rpc::Provider::Server server(executor, provider, answering);

    manager.enqueue(devices);
    executor.spawn(manager.bind());
    executor.run();

    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    printf("%s could not enumerate: %s.\n", argv[0], thrown.what());
    return 1;
  }

  printf("The device manager's loop ended, which it should not have.\n");
  return 1;
}
