/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPI service
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/ioport.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

namespace {
// What ACPICA answered, as something to put in a message. Its own strings are compiled in here --
// unlike in the kernel, where ACPI_NO_ERROR_MESSAGES takes them out.
bool failed(const char *what, ACPI_STATUS status) {
  if (ACPI_SUCCESS(status)) {
    return false;
  }

  desktop::base::logError("%s: %s", what, AcpiFormatException(status));
  return true;
}

// The service has nothing to say to a caller, and still has to take one: every bound device is
// reachable by the name the manager gave it. What is worth talking to in an ACPI namespace is the
// devices in it, and each of those is a device of its own.
class Callers : public desktop::rpc::DeviceProvider::Service {
public:
  desktop::base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(desktop::base::ChannelRef(context.paramHandles.client));
    context.reply();
    co_return;
  }

private:
  std::vector<desktop::base::Channel> held_;
};

// The service, bound to the firmware:acpi node the kernel publishes.
class Acpi : public desktop::rpc::DriverProvider::Service {
public:
  explicit Acpi(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    desktop::base::Channel told{desktop::base::ChannelRef(context.paramHandles.manager)};

    // The mapping the manager minted over the root pointer's page is closed rather than used.
    // ACPICA maps by physical address through AcpiOsMapMemory and will ask for this page along with
    // every other, so what is wanted from the device is the address the register names and not a
    // second way to reach it. The handle is taken so that declining closes it.
    desktop::base::Pageset rootPointerPage{desktop::base::PagesetRef(
        context.paramHandles.registers, static_cast<size_t>(description.getRegisterSize()))};
    desktop::base::Pageset dma{desktop::base::PagesetRef(context.paramHandles.dma, 0)};
    desktop::base::Channel transport{desktop::base::ChannelRef(context.paramHandles.transport)};

    auto rootPointer = description.getRegisterAddress();
    if (!rootPointer || !told.valid()) {
      desktop::base::logError(
          "Declining the ACPI device: it carries no root pointer, or no way to publish.");
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    sci_ = desktop::base::Interrupt(desktop::base::InterruptRef(context.paramHandles.interrupt));
    desktop::acpi::setRootPointer(rootPointer);

    if (!start()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    manager_ = std::make_unique<desktop::base::rpc::Client>(
        executor_, told.handle(), desktop::rpc::DeviceManager::kInterfaceId);
    devices_ = std::make_unique<desktop::rpc::DeviceManager::Client>(*manager_);
    manager_->start();
    told_ = std::move(told);
    node_ = description.getNode();

    // A bus is nothing to open, and still has to take a caller: every bound device is reachable by
    // the name the manager gave it.
    auto pair = desktop::base::Channel::create();
    provider_ = std::move(pair.first);
    providerServer_ = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, provider_.handle(), callers_);
    providerServer_->start();
    context.handles.provider = pair.second.release();

    // Answered before anything is enumerated, for the reason every bus answers first: the manager
    // is inside this bind and cannot take a published device until it comes back.
    context.reply();

    executor_.spawn(enumerate());
    co_return;
  }

private:
  // Everything from the root pointer to a namespace with its objects initialized.
  //
  // The order is the kernel's, and for the kernel's reasons. \_PIC(1) tells the firmware that the
  // APIC interrupt model is the one in use, which is only true once the IO APICs have been
  // programmed -- and they were, by the kernel, before user space existed, so this cannot now come
  // too early. The namespace walk has to follow AcpiInitializeObjects, because _STA has not run
  // until then and a walk before it reports devices the firmware would have said were not there.
  bool start() {
    if (failed("ACPICA will not start", AcpiInitializeSubsystem()) ||
        failed("The ACPI tables cannot be read", AcpiInitializeTables(nullptr, 0, true)) ||
        failed("The ACPI tables cannot be loaded", AcpiLoadTables()) ||
        failed("ACPI cannot be enabled", AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION)) ||
        failed("The ACPI namespace cannot be initialized",
               AcpiInitializeObjects(ACPI_FULL_INITIALIZATION))) {
      return false;
    }

    ACPI_OBJECT argument = {};
    argument.Integer.Type = ACPI_TYPE_INTEGER;
    argument.Integer.Value = 1;
    ACPI_OBJECT_LIST arguments = {.Count = 1, .Pointer = &argument};

    // Absent on a machine whose firmware never had an interrupt model to be told about, which is
    // not a failure: it means there was never anything to say.
    auto status = AcpiEvaluateObject(nullptr, ACPI_STRING("\\_PIC"), &arguments, nullptr);
    if ((status != AE_NOT_FOUND) && failed("Selecting the APIC interrupt model", status)) {
      return false;
    }

    desktop::acpi::runDeferredWork();
    return true;
  }

  desktop::base::Task enumerate() {
    size_t published = 0;

    for (const auto &device : desktop::acpi::namespaceDevices()) {
      auto request = devices_->publishRequest();
      request.setParent(node_);
      request.setName(capnp::Text::Reader(device.name.data(), device.name.size()));

      auto identifiers = request.initIdentifiers(static_cast<unsigned>(device.identifiers.size()));
      for (unsigned i = 0; i < device.identifiers.size(); ++i) {
        identifiers.set(
            i, capnp::Text::Reader(device.identifiers[i].data(), device.identifiers[i].size()));
      }

      auto registers = request.initRegisters(static_cast<unsigned>(device.registers.size()));
      for (unsigned i = 0; i < device.registers.size(); ++i) {
        registers[i].setAddress(device.registers[i].address);
        registers[i].setSize(device.registers[i].size);
        registers[i].setBusAddress(device.registers[i].address);
      }

      auto ports = request.initPorts(static_cast<unsigned>(device.ports.size()));
      for (unsigned i = 0; i < device.ports.size(); ++i) {
        ports[i].setBase(device.ports[i].base);
        ports[i].setCount(device.ports[i].count);
      }

      request.setInterruptNumber(device.interrupt.present ? device.interrupt.number : 0);
      request.setInterruptFlags(device.interrupt.flags);

      // Not a PCI function. The bridge this publishes is where PCI begins, and what is behind it is
      // PciBus's to publish and to say the requester of.
      request.setMessageRequester(0xffffffff);

      auto response = co_await request.send();
      if (!response.ok()) {
        desktop::base::logError("Publishing %s failed with %ld.", device.name.c_str(),
                                static_cast<long>(response.status()));
        continue;
      }

      ++published;
    }

    desktop::base::logInfo("The ACPI namespace describes %llu device(s).",
                           static_cast<unsigned long long>(published));

    // The manager is walking its list waiting for this. Everything above arrived after it had gone
    // past the device that produced it, so until this is said it has no way to know whether more is
    // coming -- and on this machine the PCI host bridge every disk is behind is one of them.
    auto finished = co_await devices_->enumeratedRequest().send();
    if (!finished.ok()) {
      desktop::base::logError("Saying the ACPI namespace is enumerated failed with %ld.",
                              static_cast<long>(finished.status()));
    }

    // And only now does the service stop being single threaded. Everything above ran ACPICA on this
    // one thread; from here the firmware's own events arrive on another, and what they queue runs
    // on two more.
    deliverEvents();
    co_return;
  }

  // General purpose events, which is how the firmware asks for anything: a button, a lid, a thermal
  // trip, a device appearing. Enabled after the namespace is walked, because a _PRW method says
  // which event belongs to which device and evaluating one before its device exists is evaluating
  // it against a namespace that is still being built.
  void deliverEvents() {
    desktop::acpi::startEventDelivery(sci_);

    auto status = AcpiUpdateAllGpes();
    if (ACPI_FAILURE(status)) {
      desktop::base::logError("The ACPI events cannot be enabled: %s", AcpiFormatException(status));

      return;
    }

    // Nothing consumes an event yet. What this proves is that one arrives at all -- that the line
    // is delivered, that the handler runs on its own thread without deadlocking against the
    // interpreter, and that what it queues is run.
    AcpiInstallGlobalEventHandler(reportEvent, nullptr);

    // The buttons, which are fixed events rather than general purpose ones on firmware that
    // declares them that way -- and a fixed event is not enabled by AcpiUpdateAllGpes and is
    // disabled again by ACPICA if it arrives with no handler installed, to stop one nobody is
    // listening to from arriving forever. So each is asked for by name.
    //
    // Firmware that describes its buttons as namespace devices instead declares PNP0C0C and
    // PNP0C0E, raises a general purpose event and notifies them; those arrive through the handler
    // above without any of this.
    enableButton(ACPI_EVENT_POWER_BUTTON, "power");
    enableButton(ACPI_EVENT_SLEEP_BUTTON, "sleep");
  }

  void enableButton(UINT32 event, const char *what) {
    auto status = AcpiInstallFixedEventHandler(event, reportButton, const_cast<char *>(what));
    if (status == AE_NOT_EXIST) {
      // This machine's firmware does not have that button as a fixed event, which is ordinary.
      return;
    }

    if (ACPI_FAILURE(status)) {
      desktop::base::logError("The %s button cannot be handled: %s", what,
                              AcpiFormatException(status));

      return;
    }

    status = AcpiEnableEvent(event, 0);
    if (ACPI_FAILURE(status)) {
      desktop::base::logError("The %s button cannot be enabled: %s", what,
                              AcpiFormatException(status));
    }
  }

  // Runs on the interrupt thread, inside ACPICA's own dispatch. Says it was handled, because
  // answering otherwise leaves ACPICA to disable the event as unclaimed.
  static UINT32 reportButton(void *context) {
    desktop::base::logInfo("ACPI event: the %s button was pressed.",
                           static_cast<const char *>(context));

    return ACPI_INTERRUPT_HANDLED;
  }

  // Every fixed and general purpose event, named. The handler ACPICA calls once it has decided what
  // an interrupt was, and the only consumer of one there is.
  static void reportEvent(UINT32 type, ACPI_HANDLE, UINT32 number, void *) {
    desktop::base::logInfo("ACPI event: %s %u.",
                           type == ACPI_EVENT_TYPE_GPE ? "general purpose" : "fixed", number);
  }

  desktop::base::Executor &executor_;
  desktop::base::Interrupt sci_;
  desktop::base::Channel told_;
  std::unique_ptr<desktop::base::rpc::Client> manager_;
  std::unique_ptr<desktop::rpc::DeviceManager::Client> devices_;
  desktop::base::Channel provider_;
  std::unique_ptr<desktop::rpc::DeviceProvider::Server> providerServer_;
  Callers callers_;
  uint32_t node_ = 0;
};

// What the Loader says to this process when the Device Manager opened the name it declared.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, Acpi &service)
      : executor_(executor), service_(service) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client, service_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  Acpi &service_;
  std::vector<std::unique_ptr<desktop::rpc::DriverProvider::Server>> callers_;
};
} // namespace

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  // The whole of the I/O space, in one grant.
  //
  // Not the ranges this machine's devices decode, which is what a driver asks for: AML reaches a
  // port through an OperationRegion that is not known about until the method holding it runs, and
  // ACPICA has no callback that says which ports a method is about to touch. There is no set of
  // ranges to ask for ahead of time, so there is nothing narrower to ask for. See drivers/README.md
  // on what the right already costs to hold.
  desktop::base::grantIoPorts(desktop::base::systemHandle(), 0, 0x10000);

  desktop::base::Executor executor;
  Acpi service(executor);
  ProviderImplementation answering(executor, service);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();
  executor.run();

  return 0;
}
