/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPI service
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <atomic>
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
#include <coroutine>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <pthread.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

namespace {

// Runs something on the ACPI thread and resumes here when it is done.
//
// The coroutine handle is the key, so there is nothing to look anything up in: the stray handler
// below turns the packet's key straight back into the handle it came from. The handle is alive for
// exactly as long as the coroutine is suspended, which is exactly as long as the call is running.
class OnAcpiThread {
public:
  OnAcpiThread(desktop::PortHandle port, void (*run)(void *), void *state)
      : port_(port), run_(run), state_(state) {}

  bool await_ready() const { return false; }

  void await_suspend(std::coroutine_handle<> handle) const {
    desktop::acpi::submitCall(port_, reinterpret_cast<uintptr_t>(handle.address()), run_, state_);
  }

  void await_resume() const {}

private:
  desktop::PortHandle port_;
  void (*run_)(void *);
  void *state_;
};

// Every packet the executor gets that is not a binding's is one of the above, finished.
void resumeCaller(const desktop::PortPacket &packet) {
  if (packet.type != desktop::PortPacket::Type::kUser) {
    return;
  }

  std::coroutine_handle<>::from_address(reinterpret_cast<void *>(packet.key)).resume();
}

// Bounds on what evaluate will carry back. The lengths are the firmware's to choose and a message
// has to fit in a channel, so a value larger than this is refused rather than truncated: half a
// buffer read as though it were the whole one is worse than an error.
constexpr size_t kMaxBuffer = 0x10000;
constexpr size_t kMaxElements = 512;
constexpr unsigned kMaxDepth = 8;

// One ACPI_OBJECT into the message, recursively. False for something too large or too deeply
// nested, which fails the whole call.
bool encodeValue(const ACPI_OBJECT &object, ::Value::Builder value, unsigned depth) {
  switch (object.Type) {
  case ACPI_TYPE_INTEGER:
    value.setInteger(object.Integer.Value);
    return true;

  case ACPI_TYPE_STRING:
    if (object.String.Length > kMaxBuffer) {
      return false;
    }

    value.setString(capnp::Text::Reader(object.String.Pointer, object.String.Length));
    return true;

  case ACPI_TYPE_BUFFER:
    if (object.Buffer.Length > kMaxBuffer) {
      return false;
    }

    value.setBuffer(capnp::Data::Reader(object.Buffer.Pointer, object.Buffer.Length));
    return true;

  case ACPI_TYPE_PACKAGE: {
    if ((depth >= kMaxDepth) || (object.Package.Count > kMaxElements)) {
      return false;
    }

    auto elements = value.initPackage(object.Package.Count);
    for (UINT32 i = 0; i < object.Package.Count; ++i) {
      if (!encodeValue(object.Package.Elements[i], elements[i], depth + 1)) {
        return false;
      }
    }

    return true;
  }

  default:
    // A reference, a processor, a power resource: something that names an object rather than
    // holding a value. Reported as what it was, so that one odd element does not cost the package
    // it is in.
    value.setOther(object.Type);
    return true;
  }
}

// What ACPICA answered, as something to put in a message. Its own strings are compiled in here --
// unlike in the kernel, where ACPI_NO_ERROR_MESSAGES takes them out.
bool failed(const char *what, ACPI_STATUS status) {
  if (ACPI_SUCCESS(status)) {
    return false;
  }

  desktop::base::logError("%s: %s", what, AcpiFormatException(status));
  return true;
}

// How many events there have been and what the last one was. Written by the interrupt thread inside
// ACPICA's dispatch and read by the executor, so both are atomic; the pair is not, which is why the
// count is stored last and read first.
std::atomic<uint64_t> EventCount;
std::atomic<::Event> LastEvent{::Event::NONE};

// Coroutines parked in watch(), and the executor port to wake them through.
std::vector<std::coroutine_handle<>> Watchers;
pthread_mutex_t WatcherLock = PTHREAD_MUTEX_INITIALIZER;
desktop::PortHandle ExecutorPort;

// Wakes everything parked in watch(). Called from the interrupt thread.
void reportEventToWatchers() {
  pthread_mutex_lock(&WatcherLock);
  auto waiting = std::move(Watchers);
  Watchers.clear();
  pthread_mutex_unlock(&WatcherLock);

  for (auto handle : waiting) {
    desktop::PortPacket packet = {.key = reinterpret_cast<uintptr_t>(handle.address()),
                                  .type = desktop::PortPacket::Type::kUser,
                                  .status = 0,
                                  .signal = {}};
    if (desktop::base::portSend(ExecutorPort, &packet) != desktop::SystemCallError::kSuccess) {
      desktop::base::logError("An ACPI watcher cannot be woken, and is left waiting.");
    }
  }
}

// Parks until the event count passes what the caller has already seen.
class UntilEvent {
public:
  explicit UntilEvent(uint64_t seen) : seen_(seen) {}

  bool await_ready() const { return EventCount.load(std::memory_order_acquire) > seen_; }

  bool await_suspend(std::coroutine_handle<> handle) const {
    pthread_mutex_lock(&WatcherLock);

    // Checked again under the lock: an event between await_ready and here would otherwise park a
    // coroutine that nothing is going to wake, because the wake has already happened.
    if (EventCount.load(std::memory_order_acquire) > seen_) {
      pthread_mutex_unlock(&WatcherLock);

      return false;
    }

    Watchers.push_back(handle);
    pthread_mutex_unlock(&WatcherLock);

    return true;
  }

  void await_resume() const {}

private:
  uint64_t seen_;
};

// What the firmware can be asked to do. One of these per caller.
class Firmware : public desktop::rpc::Acpi::Service {
public:
  explicit Firmware(desktop::PortHandle port) : port_(port) {}

  desktop::base::rpc::Handled evaluate(EvaluateContext context) override {
    Evaluation work = {.path = context.params().getPath().cStr()};

    co_await OnAcpiThread(port_, runEvaluate, &work);

    if (ACPI_FAILURE(work.status)) {
      desktop::base::logDebug("%s does not evaluate: %s", work.path.c_str(),
                              AcpiFormatException(work.status));
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    // Encoded here rather than on the thread that evaluated it: the message being built belongs to
    // this executor, and the buffer ACPICA allocated is plain memory that outlives the call.
    auto encoded = encodeValue(*static_cast<const ACPI_OBJECT *>(work.answer.Pointer),
                               context.results().getResult(), 0);
    ACPI_FREE(work.answer.Pointer);

    if (!encoded) {
      desktop::base::logDebug("%s answers with something too large to carry.", work.path.c_str());
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled powerOff(PowerOffContext context) override {
    desktop::base::logInfo("Turning the machine off.");

    Sleep work = {.state = ACPI_STATE_S5};
    co_await OnAcpiThread(port_, runSleep, &work);

    // Only reached when it did not work, because it does not come back when it did.
    desktop::base::logError("The machine will not turn off: %s", AcpiFormatException(work.status));
    co_return;
  }

  desktop::base::rpc::Handled reset(ResetContext context) override {
    desktop::base::logInfo("Restarting the machine.");

    Sleep work = {.state = 0};
    co_await OnAcpiThread(port_, runReset, &work);

    desktop::base::logError("The machine will not restart: %s", AcpiFormatException(work.status));
    co_return;
  }

  desktop::base::rpc::Handled batteries(BatteriesContext context) override {
    Power work;
    co_await OnAcpiThread(port_, runBatteries, &work);

    // Encoded here rather than on the thread that read it, for the reason evaluate gives: the
    // message being built belongs to this executor.
    auto listed = context.results().initBatteries(static_cast<unsigned>(work.batteries.size()));
    for (unsigned index = 0; index < work.batteries.size(); ++index) {
      const auto &reading = work.batteries[index];
      auto entry = listed[index];

      entry.setPath(reading.path.c_str());
      entry.setInstalled(reading.installed);
      entry.setDischarging(reading.discharging);
      entry.setCharging(reading.charging);
      entry.setCritical(reading.critical);
      entry.setRemaining(reading.remaining);
      entry.setLastFull(reading.lastFull);
      entry.setDesignCapacity(reading.designCapacity);
      entry.setMilliwattHours(reading.milliwattHours);
      entry.setPercent(reading.percent);
      entry.setRate(reading.rate);
      entry.setSeconds(reading.seconds);
      entry.setModel(reading.model.c_str());
      entry.setSerial(reading.serial.c_str());
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled acAdapter(AcAdapterContext context) override {
    Power work;
    co_await OnAcpiThread(port_, runAcAdapter, &work);

    context.results().setPresent(work.acPresent);
    context.results().setOnline(work.acOnline);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled watch(WatchContext context) override {
    co_await UntilEvent(context.params().getSeen());

    // The count before the event, because the interrupt thread writes them the other way round: a
    // reader that took the count last could read a count that belongs to an event it has not seen.
    auto event = LastEvent.load(std::memory_order_acquire);
    context.results().setCount(EventCount.load(std::memory_order_acquire));
    context.results().setEvent(event);
    context.reply();
    co_return;
  }

private:
  struct Evaluation {
    std::string path;

    // ACPICA's own allocation, freed by the caller once it has been read. The length is the
    // firmware's to choose, so the buffer cannot be one on the stack.
    ACPI_BUFFER answer = {ACPI_ALLOCATE_BUFFER, nullptr};
    ACPI_STATUS status = AE_OK;
  };

  struct Sleep {
    UINT8 state;
    ACPI_STATUS status = AE_OK;
  };

  struct Power {
    std::vector<desktop::acpi::BatteryReading> batteries;
    bool acPresent = false;
    bool acOnline = false;
  };

  // Everything below runs on the ACPI thread. Nothing in them touches the executor or anything it
  // owns; what they write is read after the await that submitted them has resumed.
  static void runEvaluate(void *state) {
    auto &work = *static_cast<Evaluation *>(state);

    work.status =
        AcpiEvaluateObject(nullptr, ACPI_STRING(work.path.c_str()), nullptr, &work.answer);

    // An object that produced nothing at all -- a method with no return value -- succeeds and
    // leaves nothing to read, which is not something this can answer with.
    if (ACPI_SUCCESS(work.status) && !work.answer.Pointer) {
      work.status = AE_NULL_OBJECT;
    }
  }

  static void runSleep(void *state) {
    auto &work = *static_cast<Sleep *>(state);

    work.status = AcpiEnterSleepStatePrep(work.state);
    if (ACPI_FAILURE(work.status)) {
      return;
    }

    // Interrupts stay on, which a kernel would turn off here. There is no way to turn them off from
    // a program and nothing to gain by it: what the register write does is stop the machine.
    work.status = AcpiEnterSleepState(work.state);
  }

  static void runReset(void *state) {
    auto &work = *static_cast<Sleep *>(state);
    work.status = AcpiReset();
  }

  static void runBatteries(void *state) {
    desktop::acpi::readBatteries(static_cast<Power *>(state)->batteries);
  }

  static void runAcAdapter(void *state) {
    auto &work = *static_cast<Power *>(state);
    work.acPresent = desktop::acpi::readAcAdapter(work.acOnline);
  }

  desktop::PortHandle port_;
};

// A caller reaches the interface above by opening `firmware/0` through the DeviceRegistry, which is
// how every bound device is reached. The service's own name is the Device Manager's, and what it
// answers there is DriverProvider.
class Callers : public desktop::rpc::DeviceProvider::Service {
public:
  explicit Callers(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto firmware = std::make_unique<Firmware>(executor_.port());
    auto server = std::make_unique<desktop::rpc::Acpi::Server>(
        executor_, context.paramHandles.client, *firmware);
    server->start();

    held_.push_back({std::move(firmware), std::move(server)});
    context.reply();
    co_return;
  }

private:
  struct Held {
    std::unique_ptr<Firmware> firmware;
    std::unique_ptr<desktop::rpc::Acpi::Server> server;
  };

  desktop::base::Executor &executor_;
  std::vector<Held> held_;
};

// The service, bound to the firmware:acpi node the kernel publishes.
class AcpiBus : public desktop::rpc::DriverProvider::Service {
public:
  explicit AcpiBus(desktop::base::Executor &executor) : executor_(executor), callers_(executor) {}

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
        failed("ACPI cannot be enabled", AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION))) {
      return false;
    }

    // Between the two, because an _INI method may read the controller and one that runs before the
    // regions work reads nothing.
    desktop::acpi::installEmbeddedController();

    if (failed("The ACPI namespace cannot be initialized",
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
      request.setPciSegment(device.pciSegment);
      request.setPciStartBus(device.pciStartBus);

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

    // Only the handler, which evaluates nothing. Finding the battery devices means evaluating _STA,
    // and from here on the executor thread may not run the interpreter -- so the search happens on
    // the command thread, at the first call that wants it. See services/acpi/acpi.md.
    desktop::acpi::setPowerChangeHandler(reportPowerChange);

    auto status = AcpiUpdateAllGpes();
    if (ACPI_FAILURE(status)) {
      desktop::base::logError("The ACPI events cannot be enabled: %s", AcpiFormatException(status));

      return;
    }

    // Named rather than consumed. What a caller acts on arrives through watch(); this is what says
    // an event reached ACPICA at all -- that the line is delivered, that the handler runs on its
    // own thread without deadlocking against the interpreter, and that what it queues is run.
    AcpiInstallGlobalEventHandler(reportEvent, nullptr);

    // The buttons, which are fixed events rather than general purpose ones on firmware that
    // declares them that way -- and a fixed event is not enabled by AcpiUpdateAllGpes and is
    // disabled again by ACPICA if it arrives with no handler installed, to stop one nobody is
    // listening to from arriving forever. So each is asked for by name.
    //
    // Firmware that describes its buttons as namespace devices instead declares PNP0C0C and
    // PNP0C0E, raises a general purpose event and notifies them; those arrive through the handler
    // above without any of this.
    static const Button kPower = {"power", ::Event::POWER_BUTTON};
    static const Button kSleep = {"sleep", ::Event::SLEEP_BUTTON};
    if (!(AcpiGbl_FADT.Flags & ACPI_FADT_POWER_BUTTON)) {
      enableButton(ACPI_EVENT_POWER_BUTTON, kPower);
    }
    if (!(AcpiGbl_FADT.Flags & ACPI_FADT_SLEEP_BUTTON)) {
      enableButton(ACPI_EVENT_SLEEP_BUTTON, kSleep);
    }
  }

  struct Button {
    const char *name;
    ::Event event;
  };

  void enableButton(UINT32 event, const Button &which) {
    auto status = AcpiInstallFixedEventHandler(event, reportButton, const_cast<Button *>(&which));
    if (status == AE_NOT_EXIST) {
      // This machine's firmware does not have that button as a fixed event, which is ordinary.
      return;
    }

    if (ACPI_FAILURE(status)) {
      desktop::base::logError("The %s button cannot be handled: %s", which.name,
                              AcpiFormatException(status));

      return;
    }
  }

  // Runs on the interrupt thread, inside ACPICA's own dispatch. Says it was handled, because
  // answering otherwise leaves ACPICA to disable the event as unclaimed.
  static UINT32 reportButton(void *context) {
    auto which = static_cast<const Button *>(context);
    desktop::base::logInfo("ACPI event: the %s button was pressed.", which->name);

    // The event before the count, because a watcher reads the count last and would otherwise be
    // told about an event whose identity had not been written yet.
    LastEvent.store(which->event, std::memory_order_release);
    EventCount.fetch_add(1, std::memory_order_acq_rel);
    reportEventToWatchers();

    return ACPI_INTERRUPT_HANDLED;
  }

  // Runs on a worker thread, because ACPICA queues a notification through AcpiOsExecute rather than
  // running it where the interrupt arrived. What it says is only that something about the machine's
  // power moved; which battery is not carried, because what a caller does is read them all again.
  static void reportPowerChange() {
    LastEvent.store(::Event::BATTERY_CHANGED, std::memory_order_release);
    EventCount.fetch_add(1, std::memory_order_acq_rel);
    reportEventToWatchers();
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
  ProviderImplementation(desktop::base::Executor &executor, AcpiBus &service)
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
  AcpiBus &service_;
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
  ExecutorPort = executor.port();
  AcpiBus service(executor);
  ProviderImplementation answering(executor, service);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();
  executor.run(resumeCaller);

  return 0;
}
