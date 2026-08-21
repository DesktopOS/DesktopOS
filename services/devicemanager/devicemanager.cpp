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
class DeviceManager : public desktop::rpc::DeviceRegistry::Service {
public:
  DeviceManager(desktop::base::Executor &executor, desktop::SystemHandle system,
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
      driver.identifiers = std::move(declaration.devices);

      printf("%s drives", driver.service.c_str());
      for (const auto &identifier : driver.identifiers) {
        printf(" %s", identifier.c_str());
      }

      printf(" as %s.\n", driver.deviceClass.c_str());
      drivers_.push_back(std::move(driver));
    }
  }

  // Every device in the table, offered to the drivers that claim it.
  //
  // Identifiers are walked in the order the device lists them, which the firmware already ordered
  // most specific first, and the first driver that takes one decides. So there is no score and no
  // priority anywhere: a device that says what particular thing it is before it says what kind of
  // thing it is gets the particular driver when one exists.
  //
  // One coroutine rather than a call per device, because every step of an offer waits for a reply
  // and Task cannot carry one back.
  desktop::base::Task bind(const desktop::DeviceTable &table) {
    for (auto device : table) {
      auto taken = false;

      for (auto identifier : device.identifiers) {
        for (auto &driver : drivers_) {
          if (taken || !driver.claims(identifier)) {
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
          uint64_t offset = 0;
          uintptr_t dmaAddress = 0;

          try {
            // A pageset begins on a page and a device does not have to. The virt board packs eight
            // virtio-mmio transports into one page, so seven of every eight begin part way through
            // one, and a driver handed a pageset and no offset would be reading the registers of
            // whichever transport shares its page.
            if (device.registerCount && device.registers[0].size) {
              auto address = device.registers[0].address;
              auto page = address & ~uint64_t{kPageSize - 1};
              offset = address - page;
              registers = desktop::base::PagesetRef::createPhysical(
                  system_, static_cast<uintptr_t>(page),
                  static_cast<size_t>(offset + device.registers[0].size));
            }

            if (device.interruptCount) {
              line = desktop::base::InterruptRef::create(system_, device.interrupts[0].number,
                                                         device.interrupts[0].flags);
            }

            dma = desktop::base::PagesetRef::createContiguous(system_, kDmaPoolSize, 0, dmaAddress);
          } catch (const std::exception &thrown) {
            printf("%.*s could not be prepared: %s.\n", static_cast<int>(device.name.size()),
                   device.name.data(), thrown.what());
            continue;
          }

          auto request = driver.provider->bindRequest();
          auto description = request.initDevice();
          description.setNode(device.index);
          // Sized rather than passed as a C string. The table's strings are NUL terminated and a
          // view of one carries that, but nothing in the type says so, and a reader built from a
          // pointer alone would be one more thing depending on it.
          description.setName(capnp::Text::Reader(device.name.data(), device.name.size()));

          unsigned count = 0;
          for ([[maybe_unused]] auto entry : device.identifiers) {
            ++count;
          }

          auto names = description.initIdentifiers(count);
          unsigned at = 0;
          for (auto entry : device.identifiers) {
            names.set(at++, capnp::Text::Reader(entry.data(), entry.size()));
          }

          if (device.registerCount) {
            description.setRegisterAddress(device.registers[0].address);
            description.setRegisterSize(device.registers[0].size);
          }

          description.setRegisterOffset(offset);
          if (device.interruptCount) {
            description.setInterruptNumber(device.interrupts[0].number);
          }

          description.setDmaAddress(dmaAddress);
          description.setDmaSize(kDmaPoolSize);

          request.handles.registers = registers.handle();
          request.handles.interrupt = line.handle();
          request.handles.dma = dma.handle();

          auto response = co_await request.send();
          if (!response.ok()) {
            // A decline is the ordinary answer, not a failure: every virtio-mmio transport on the
            // virt board carries the same compatible string and most of the slots are empty.
            if (response.status() != desktop::SystemCallError::kNotFound) {
              printf("%s would not take %.*s: %ld.\n", driver.service.c_str(),
                     static_cast<int>(device.name.size()), device.name.data(),
                     static_cast<long>(response.status()));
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

          Bound taken_device;
          taken_device.deviceClass = driver.deviceClass;
          taken_device.name =
              driver.deviceClass + "/" + std::to_string(indexIn(driver.deviceClass));
          taken_device.provider =
              desktop::base::Channel(desktop::base::ChannelRef(response.handles.provider));
          taken_device.transport = std::make_unique<desktop::base::rpc::Client>(
              executor_, taken_device.provider.handle(),
              desktop::rpc::DeviceProvider::kInterfaceId);
          taken_device.connect =
              std::make_unique<desktop::rpc::DeviceProvider::Client>(*taken_device.transport);
          taken_device.transport->start();

          printf("%s took %.*s as %s.\n", driver.service.c_str(),
                 static_cast<int>(device.name.size()), device.name.data(),
                 taken_device.name.c_str());

          bound_.push_back(std::move(taken_device));
          taken = true;
        }
      }
    }

    printf("%llu device(s) bound.\n", static_cast<unsigned long long>(bound_.size()));

    // Ends the first of the two turns main takes on this executor. Everything below binding is
    // answering, and nothing may be answered until binding is done.
    executor_.stop();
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
  std::vector<Bound> bound_;
};

// What the Loader says to this process when somebody opened the name it declared.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, DeviceManager &manager)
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
  DeviceManager &manager_;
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

  DeviceManager manager(executor, system, bootstrap);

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

    executor.spawn(manager.bind(devices));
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
