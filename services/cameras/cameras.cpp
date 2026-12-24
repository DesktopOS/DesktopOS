/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The camera service
 *   Desktop Camera Service
 **********************************************************/
#include "item.h"
#include "pool.h"

#include <algorithm>
#include <bar/publisher.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <camera.capnp.h>
#include <camera.rpc.h>
#include <cameras.capnp.h>
#include <cameras.rpc.h>
#include <chrono>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>

// The machine's cameras, shared between the programs that may use them and named on the bar while
// one does. A driver streams to one connection, this service's, and each picture is copied to every
// program's own memory: a program that is slow, or that has stopped, neither holds the others back
// nor sees another picture. See drivers/camera.md#the-camera-service.
namespace desktop::cameras {
namespace {
constexpr size_t kPageSize = 0x1000;

// How long the bar goes on naming the programs that used a camera, so that one that takes a single
// picture is seen.
constexpr auto kLinger = std::chrono::seconds(5);

class Connection;

// A stream's memory, mapped here: a driver's to read, or a program's to write.
struct Pictures {
  base::Pageset pages;
  base::Vmar mapping;
  uint8_t *memory = nullptr;
  uint32_t placeSize = 0;
  uint32_t places = 0;

  void map(MemoryPermissions permissions) {
    auto size = (size_t{placeSize} * places + kPageSize - 1) & ~(kPageSize - 1);
    mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
    memory = reinterpret_cast<uint8_t *>(mapping.map(pages, size, permissions));
  }
  uint8_t *at(uint32_t place) const { return memory + size_t{place} * placeSize; }
};

struct Format {
  ::CameraEncoding encoding = ::CameraEncoding::MJPEG;
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<uint32_t> intervals;
  bool bt709 = false;
  bool fullRange = false;
};

// A camera, and its stream while a program uses it.
struct Device {
  explicit Device(base::Executor &executor) : changes(executor) {}

  // The driver's name for it, and what the service's list says.
  std::string name;
  std::string identity;
  std::string title;
  bool infrared = false;
  std::vector<Format> formats;

  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::CameraDevice::Client> client;

  // Whether it can be used: it has said what it is, and is still here.
  bool ready = false;
  bool gone = false;

  // Held while the stream starts or stops.
  base::AsyncMutex changes;
  bool streaming = false;
  uint64_t runs = 0;
  uint16_t format = 0;
  uint32_t interval = 0;
  Pictures pictures;
  std::vector<Connection *> users;
};

class Service {
public:
  explicit Service(base::Executor &executor);
  ~Service();

  // Follows the cameras the machine has, from the first connection on.
  void begin() {
    if (!std::exchange(following_, true)) {
      executor_.spawn(follow());
    }
  }
  void connectItem(base::Channel client) { publisher_.connect(std::move(client)); }
  void connectProgram(base::Channel client, std::string program, base::Process payer);

  base::Executor &executor() { return executor_; }
  const std::vector<std::shared_ptr<Device>> &devices() const { return devices_; }
  uint32_t generation() const { return generation_; }
  base::Waiters &changed() { return changed_; }

  // Has `device` stream to `connection`, starting it if nothing does, and stops it again with its
  // last.
  base::Async<SystemCallError> join(std::shared_ptr<Device> device, Connection &connection,
                                    uint16_t format, uint32_t interval);
  base::Async<bool> leave(std::shared_ptr<Device> device, Connection &connection);

private:
  base::Task follow();
  base::Task describe(std::shared_ptr<Device> device);
  base::Task copy(std::shared_ptr<Device> device, uint64_t run);
  base::Task linger(uint64_t use);
  base::Async<bool> stop(Device &device);
  void listChanged();
  void usesChanged();

  base::Executor &executor_;
  bool following_ = false;
  std::unique_ptr<base::rpc::Client> registryTransport_;
  std::unique_ptr<rpc::DeviceRegistry::Client> registry_;
  std::vector<std::shared_ptr<Device>> devices_;
  uint32_t generation_ = 1;
  base::Waiters changed_;
  std::vector<std::unique_ptr<Connection>> connections_;

  // The bar's item only says something, so it acts on nothing.
  bar::Actions actions_;
  bar::Publisher publisher_;
  std::vector<Use> uses_;
  std::vector<Use> last_;
  uint64_t useChanges_ = 0;
};

// A program's connection.
class Connection : public rpc::Cameras::Service {
public:
  Connection(cameras::Service &service, base::Channel channel, std::string program,
             base::Process payer)
      : service_(service), program_(std::move(program)), payer_(std::move(payer)),
        changes_(service.executor()), arrived_(service.executor()),
        server_(service.executor(), std::move(channel), *this) {
    server_.onEnded([](void *self) { static_cast<Connection *>(self)->ended(); }, this);
    server_.start();
  }

  const std::string &program() const { return program_; }
  bool finished() const { return left_ && server_.finished() && server_.idle(); }

  base::rpc::Handled list(ListContext context) override {
    auto since = context.params().getSince();
    if (since && listing_) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    if (since) {
      listing_ = true;
      while (!ended_ && (since == service_.generation())) {
        co_await service_.changed();
      }
      listing_ = false;
    }

    std::vector<std::shared_ptr<Device>> ready;
    for (const auto &device : service_.devices()) {
      if (device->ready && !device->gone) {
        ready.push_back(device);
      }
    }
    auto results = context.results();
    results.setGeneration(service_.generation());
    auto cameras = results.initCameras(static_cast<unsigned>(ready.size()));
    for (unsigned index = 0; index < ready.size(); ++index) {
      const auto &device = *ready[index];
      auto camera = cameras[index];
      camera.setIdentity(device.identity.c_str());
      camera.setName(device.title.c_str());
      camera.setInfrared(device.infrared);
      auto formats = camera.initFormats(static_cast<unsigned>(device.formats.size()));
      for (unsigned at = 0; at < device.formats.size(); ++at) {
        const auto &format = device.formats[at];
        auto entry = formats[at];
        entry.setEncoding(format.encoding);
        entry.setWidth(format.width);
        entry.setHeight(format.height);
        entry.setBt709(format.bt709);
        entry.setFullRange(format.fullRange);
        auto intervals = entry.initIntervals(static_cast<unsigned>(format.intervals.size()));
        for (unsigned each = 0; each < format.intervals.size(); ++each) {
          intervals.set(each, format.intervals[each]);
        }
      }
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled start(StartContext context) override {
    std::string identity = context.params().getIdentity().cStr();
    auto format = context.params().getFormat();
    auto interval = context.params().getInterval();
    auto held = co_await changes_.lock();
    if (device_ || ended_) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    const auto &devices = service_.devices();
    auto found = std::find_if(devices.begin(), devices.end(), [&](const auto &device) {
      return device->ready && !device->gone && (device->identity == identity);
    });
    if ((found == devices.end()) || (format >= (*found)->formats.size())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto device = *found;
    auto status = co_await service_.join(device, *this, format, interval);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    device_ = device;
    auto results = context.results();
    context.handles.pages = pictures_.pages.duplicate(
        PagesetRights::kRead | PagesetRights::kDuplicate | PagesetRights::kTransfer);
    results.setFrameSize(pictures_.placeSize);
    results.setFrames(pictures_.places);
    results.setFormat(device->format);
    results.setInterval(device->interval);
    context.reply();
    co_return;
  }

  base::rpc::Handled nextFrame(NextFrameContext context) override {
    if (!device_) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (waiting_) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    pool_.giveBack();
    waiting_ = true;
    auto stream = streams_;
    while ((stream == streams_) && (over_ == SystemCallError::kSuccess) && !pool_.waiting()) {
      co_await arrived_;
    }
    waiting_ = false;
    if ((stream != streams_) || !pool_.waiting()) {
      context.fail((stream != streams_) ? SystemCallError::kCanceled : over_);
      co_return;
    }
    auto picture = pool_.take();
    auto results = context.results();
    results.setFrame(picture.place);
    results.setLength(picture.length);
    results.setTime(picture.time);
    results.setSequence(picture.sequence);
    context.reply();
    co_return;
  }

  base::rpc::Handled stop(StopContext context) override {
    if (!(co_await leave())) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    context.reply();
    co_return;
  }

  // Makes the places for a stream's pictures, as large as the driver's. Throws without the memory.
  void prepare(uint32_t placeSize) {
    pictures_ = {};
    pictures_.placeSize = placeSize;
    pictures_.places = kPlaces;
    auto size = (size_t{placeSize} * kPlaces + kPageSize - 1) & ~(kPageSize - 1);
    pictures_.pages = base::Pageset::create(size);
    pictures_.pages.alloc(0, size);
    pictures_.pages.chargeIfRunning(payer_.handle());
    pictures_.map(MemoryPermissions::kReadWrite);
    pool_ = {};
    over_ = SystemCallError::kSuccess;
  }

  void picture(const uint8_t *bytes, Picture picture) {
    picture.place = pool_.place();
    memcpy(pictures_.at(picture.place), bytes, picture.length);
    pool_.filled(picture);
    arrived_.notify();
  }

  // The camera's stream ended by itself.
  void streamOver(SystemCallError status) {
    over_ = status;
    arrived_.notify();
  }

private:
  void ended() {
    ended_ = true;
    service_.changed().notify();
    service_.executor().spawn(close());
  }

  base::Task close() {
    (void)co_await leave();
    left_ = true;
  }

  // Leaves the camera, if this has one, after anything it is doing to it. The pictures already
  // taken stay readable until the program drops the memory.
  base::Async<bool> leave() {
    auto held = co_await changes_.lock();
    if (!device_) {
      co_return false;
    }
    auto device = std::exchange(device_, nullptr);
    ++streams_;
    arrived_.notify();
    (void)co_await service_.leave(device, *this);
    pictures_ = {};
    co_return true;
  }

  cameras::Service &service_;
  std::string program_;
  base::Process payer_;

  // Held while this starts using a camera or leaves one, since `pictures_` is the one stream's: a
  // program may ask for the next camera before the last has stopped.
  base::AsyncMutex changes_;
  std::shared_ptr<Device> device_;
  Pictures pictures_;
  Pool pool_;
  uint64_t streams_ = 0;
  SystemCallError over_ = SystemCallError::kSuccess;
  bool waiting_ = false;
  bool listing_ = false;
  bool ended_ = false;
  bool left_ = false;
  base::Waiters arrived_;
  rpc::Cameras::Server server_;
};

Service::Service(base::Executor &executor)
    : executor_(executor), changed_(executor), publisher_(executor, actions_) {}
Service::~Service() = default;

void Service::connectProgram(base::Channel client, std::string program, base::Process payer) {
  std::erase_if(connections_, [](const auto &connection) { return connection->finished(); });
  connections_.push_back(
      std::make_unique<Connection>(*this, std::move(client), std::move(program), std::move(payer)));
}

base::Async<SystemCallError> Service::join(std::shared_ptr<Device> device, Connection &connection,
                                           uint16_t format, uint32_t interval) {
  auto held = co_await device->changes.lock();
  if (device->gone) {
    co_return SystemCallError::kNotFound;
  }

  auto started = false;
  if (!device->streaming) {
    auto request = device->client->startRequest();
    request.setFormat(format);
    request.setInterval(interval);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      base::logWarning("%s would not start for %s (%ld).", device->title.c_str(),
                       connection.program().c_str(), static_cast<long>(answer.status()));
      co_return device->gone ? SystemCallError::kNotFound : SystemCallError::kNotReady;
    }
    device->format = format;
    device->interval = answer.results().getInterval();
    device->pictures = {};
    device->pictures.pages = answer.handles.pages.take();
    device->pictures.placeSize = answer.results().getFrameSize();
    device->pictures.places = answer.results().getFrames();
    device->streaming = true;
    started = true;
  }

  auto status = SystemCallError::kSuccess;
  try {
    if (started) {
      device->pictures.map(MemoryPermissions::kRead);
    }
    connection.prepare(device->pictures.placeSize);
  } catch (const std::exception &thrown) {
    base::logError("No memory for pictures for %s: %s.", connection.program().c_str(),
                   thrown.what());
    status = SystemCallError::kNoMemory;
  }
  if (status != SystemCallError::kSuccess) {
    if (started) {
      (void)co_await stop(*device);
    }
    co_return status;
  }

  device->users.push_back(&connection);
  if (started) {
    executor_.spawn(copy(device, ++device->runs));
  }
  usesChanged();
  co_return SystemCallError::kSuccess;
}

base::Async<bool> Service::leave(std::shared_ptr<Device> device, Connection &connection) {
  auto held = co_await device->changes.lock();
  if (!std::erase(device->users, &connection)) {
    co_return false;
  }
  usesChanged();
  if (device->users.empty() && device->streaming) {
    (void)co_await stop(*device);
  }
  co_return true;
}

// Stops the driver's stream, with `changes` held.
base::Async<bool> Service::stop(Device &device) {
  device.streaming = false;
  ++device.runs;
  if (!device.gone) {
    (void)co_await device.client->stopRequest().send();
  }
  device.pictures = {};
  co_return true;
}

// Takes each picture the driver has and copies it to every program using the camera.
base::Task Service::copy(std::shared_ptr<Device> device, uint64_t run) {
  auto status = SystemCallError::kSuccess;
  while (device->runs == run) {
    auto taken = co_await device->client->nextFrameRequest().send();
    if (device->runs != run) {
      break;
    }
    if (!taken.ok()) {
      status = taken.status();
      break;
    }
    auto results = taken.results();
    if ((results.getFrame() >= device->pictures.places) ||
        (results.getLength() > device->pictures.placeSize)) {
      status = SystemCallError::kUnexpected;
      break;
    }
    const auto *bytes = device->pictures.at(results.getFrame());
    for (auto *user : device->users) {
      user->picture(bytes, {0, results.getLength(), results.getTime(), results.getSequence()});
    }
  }
  if (device->runs != run) {
    co_return;
  }

  // It ended by itself. Its programs are told and stay with it until each stops, and one that
  // starts it again then does so afresh.
  base::logWarning("%s stopped by itself (%ld).", device->title.c_str(), static_cast<long>(status));
  if (status == SystemCallError::kPeerClosed) {
    status = SystemCallError::kCanceled;
  }
  auto held = co_await device->changes.lock();
  if (device->runs == run) {
    (void)co_await stop(*device);
    for (auto *user : std::exchange(device->users, {})) {
      user->streamOver(status);
    }
    usesChanged();
  }
}

// Follows the camera class: each device that appears is opened once, over a connection kept until
// it goes.
base::Task Service::follow() {
  auto opened = co_await base::openService(executor_, "devices");
  if (!opened.ok()) {
    base::logError("The device registry could not be reached (%ld), so there are no cameras.",
                   static_cast<long>(opened.status()));
    co_return;
  }
  registryTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                           rpc::DeviceRegistry::kInterfaceId);
  registry_ = std::make_unique<rpc::DeviceRegistry::Client>(*registryTransport_);
  registryTransport_->start();
  uint64_t generation = 0;
  for (;;) {
    auto watch = registry_->watchRequest();
    watch.setClass("camera");
    watch.setGeneration(generation);
    auto watched = co_await watch.send();
    if (!watched.ok()) {
      base::logError("Watching the cameras failed (%ld).", static_cast<long>(watched.status()));
      co_return;
    }
    generation = watched.results().getGeneration();
    std::vector<std::string> names;
    for (auto name : watched.results().getDevices()) {
      names.emplace_back(name.cStr());
    }

    auto lost = std::erase_if(devices_, [&](const auto &device) {
      if (std::ranges::find(names, device->name) != names.end()) {
        return false;
      }
      device->gone = true;
      base::logInfo("%s is gone.",
                    device->title.empty() ? device->name.c_str() : device->title.c_str());
      return true;
    });
    if (lost) {
      listChanged();
    }
    for (const auto &name : names) {
      auto known = std::any_of(devices_.begin(), devices_.end(),
                               [&](const auto &device) { return device->name == name; });
      if (!known) {
        auto device = std::make_shared<Device>(executor_);
        device->name = name;
        devices_.push_back(device);
        executor_.spawn(describe(device));
      }
    }
  }
}

// Opens a camera and lists it once it has said what it is.
base::Task Service::describe(std::shared_ptr<Device> device) {
  auto open = registry_->openRequest();
  open.setName(device->name.c_str());
  auto reached = co_await open.send();
  if (!reached.ok()) {
    base::logWarning("%s could not be opened (%ld).", device->name.c_str(),
                     static_cast<long>(reached.status()));
    co_return;
  }
  device->transport = std::make_unique<base::rpc::Client>(executor_, reached.handles.device.take(),
                                                          rpc::CameraDevice::kInterfaceId);
  device->client = std::make_unique<rpc::CameraDevice::Client>(*device->transport);
  device->transport->start();
  auto information = co_await device->client->infoRequest().send();
  if (!information.ok()) {
    base::logWarning("%s did not say what it is (%ld).", device->name.c_str(),
                     static_cast<long>(information.status()));
    co_return;
  }

  auto results = information.results();
  std::string identity = results.getIdentity().cStr();
  std::string title = results.getName().cStr();
  device->infrared = results.getInfrared();
  for (auto format : results.getFormats()) {
    Format one{format.getEncoding(), format.getWidth(),    format.getHeight(), {},
               format.getBt709(),    format.getFullRange()};
    for (auto interval : format.getIntervals()) {
      one.intervals.push_back(interval);
    }
    device->formats.push_back(std::move(one));
  }

  // Another of the same model, or of the same name, has its number after it.
  auto unique = [this](const std::string &wanted, const char *mark, std::string Device::*member) {
    auto taken = wanted;
    for (unsigned number = 2;
         std::any_of(devices_.begin(), devices_.end(),
                     [&](const auto &other) { return other->ready && (*other).*member == taken; });
         ++number) {
      taken = wanted + mark + std::to_string(number);
    }
    return taken;
  };
  device->identity = unique(identity, "#", &Device::identity);
  device->title = unique(title, " ", &Device::title);
  device->ready = true;
  base::logInfo("%s is \"%s\", %s%s, with %zu format(s).", device->name.c_str(),
                device->title.c_str(), device->identity.c_str(),
                device->infrared ? ", infrared" : "", device->formats.size());
  listChanged();
}

void Service::listChanged() {
  // Zero stays an immediate read, also once the count wraps.
  if (!++generation_) {
    ++generation_;
  }
  changed_.notify();
}

void Service::usesChanged() {
  std::vector<Use> uses;
  for (const auto &device : devices_) {
    for (const auto *user : device->users) {
      uses.push_back({user->program(), device->title});
    }
  }
  if (uses == uses_) {
    return;
  }
  for (const auto &use : uses) {
    if (std::ranges::find(uses_, use) == uses_.end()) {
      base::logInfo("%s uses %s.", use.program.c_str(), use.camera.c_str());
    }
  }
  for (const auto &use : uses_) {
    if (std::ranges::find(uses, use) == uses.end()) {
      base::logInfo("%s no longer uses %s.", use.program.c_str(), use.camera.c_str());
    }
  }
  ++useChanges_;
  if (uses.empty()) {
    last_ = std::move(uses_);
    executor_.spawn(linger(useChanges_));
  }
  uses_ = std::move(uses);
  publisher_.publish(stateOf(uses_, last_, true));
}

base::Task Service::linger(uint64_t use) {
  auto timer = base::Timer::create();
  timer.setAfter(kLinger);
  (void)co_await base::Awaitable(executor_, timer.handle());
  if (use == useChanges_) {
    last_.clear();
    publisher_.publish(stateOf(uses_, last_, false));
  }
}

class ProviderImplementation : public rpc::Provider::Service {
public:
  explicit ProviderImplementation(cameras::Service &service) : service_(service) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto params = context.params();
    std::string name = params.getService().cStr();
    auto client = context.paramHandles.client.take();
    if (name == "bar.camera") {
      service_.connectItem(std::move(client));
    } else {
      service_.connectProgram(std::move(client), params.getApplication().cStr(),
                              context.paramHandles.payer.take());
    }

    // The cameras are followed once the first connection is answered, since nothing here calls out
    // before then.
    context.reply();
    service_.begin();
    co_return;
  }

private:
  cameras::Service &service_;
};
} // namespace
} // namespace desktop::cameras

int main(int, char *[], char *[]) {
  using namespace desktop;
  auto provider = base::providerChannel();
  if (!provider.isValid()) {
    base::logWarning("Not started as a service.");
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    base::logWarning("Could not create an executor.");
    return 1;
  }

  try {
    cameras::Service service(executor);
    cameras::ProviderImplementation provided(service);
    rpc::Provider::Server server(executor, base::Channel(provider), provided);
    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    base::logError("The camera service stopped: %s.", thrown.what());
    return 1;
  }

  base::logError("Executor returned unexpectedly.");
  return 1;
}
