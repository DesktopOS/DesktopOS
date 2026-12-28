/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SSH server
 *   SSH Server
 **********************************************************/
#include "../keys/wire.h"
#include "connection.h"
#include "guard.h"
#include "publickey.h"
#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <bit>
#include <cerrno>
#include <cstring>
#include <ifaddrs.h>
#include <keys.rpc.h>
#include <list>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <policy.rpc.h>
#include <poll.h>
#include <random>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/store.h>
#include <ssh.rpc.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vfs.rpc.h>

// Lets other computers log in to this one while Remote Login is on, with the keys the Policy
// service keeps. It listens, passes bytes on, and starts and ends the programs that speak SSH, each
// of its connections on a thread of its own (connection.h); it reads none of what clients send. See
// services/ssh.md.
namespace desktop::ssh {
namespace {
constexpr uint16_t kPort = 22;

// The key agent's name for this computer's key.
constexpr const char *kKeyLabel = "remote-login";
constexpr std::string_view kKeyType = "ssh-ed25519";

// The most connections nobody has logged in on, from one address and in all, and the most others.
constexpr size_t kMostUnknownFromOne = 4;
constexpr size_t kMostUnknown = 16;
constexpr size_t kMostSessions = 32;

// How long to wait before asking a service that failed again.
constexpr auto kRetry = std::chrono::seconds(2);

// A service any thread may ask, opened again once it has ended.
template <typename Interface> class Asked {
public:
  explicit Asked(const char *name) : name_(name) {}

  struct Opened {
    explicit Opened(base::Channel channel)
        : transport(std::move(channel), Interface::kInterfaceId), client(transport) {}
    base::rpc::Client transport;
    typename Interface::Client client;
  };

  // Nothing if it cannot be opened.
  std::shared_ptr<Opened> get() {
    std::lock_guard held(lock_);
    if (!opened_ || base::connectionLost(opened_->transport)) {
      opened_.reset();
      auto answer = base::openService(name_);
      if (!answer.ok()) {
        base::logWarning("The %s service could not be reached: %ld.", name_,
                         static_cast<long>(answer.status()));
        return nullptr;
      }
      opened_ = std::make_shared<Opened>(answer.handles.service.take());
    }
    return opened_;
  }

private:
  const char *name_;
  std::mutex lock_;
  std::shared_ptr<Opened> opened_;
};

std::vector<InterfaceAddress> ownAddresses() {
  std::vector<InterfaceAddress> addresses;
  ifaddrs *listed = nullptr;
  if (getifaddrs(&listed)) {
    return addresses;
  }
  for (auto *each = listed; each; each = each->ifa_next) {
    auto address = each->ifa_addr ? Address::of(each->ifa_addr) : std::nullopt;
    if (!address) {
      continue;
    }
    unsigned prefix = 0;
    if (auto mask = each->ifa_netmask ? Address::of(each->ifa_netmask) : std::nullopt) {
      for (auto byte : mask->bytes) {
        prefix += static_cast<unsigned>(std::popcount(byte));
      }
    }
    addresses.push_back({each->ifa_name, *address, prefix});
  }
  freeifaddrs(listed);
  return addresses;
}

uint16_t portOf(const sockaddr_storage &address) {
  return ntohs((address.ss_family == AF_INET)
                   ? reinterpret_cast<const sockaddr_in &>(address).sin_port
                   : reinterpret_cast<const sockaddr_in6 &>(address).sin6_port);
}

class Server final : public Host {
public:
  explicit Server(base::Executor &executor)
      : executor_(executor), policy_("policy"), keys_("keys"), wake_(eventfd(0, EFD_NONBLOCK)) {}

  // Runs until Remote Login is off, and then stops the executor.
  base::Task run() {
    co_await personChosen();
    std::unique_ptr<base::rpc::Client> transport;
    for (uint32_t seen = 0;;) {
      if (!transport || base::connectionLost(*transport)) {
        auto opened = co_await base::openService(executor_, "policy");
        if (!opened.ok()) {
          base::logWarning("The Policy service could not be reached: %ld.",
                           static_cast<long>(opened.status()));
          co_await delay();
          continue;
        }
        transport = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                        rpc::Policy::kInterfaceId);
        transport->start();
        seen = 0;
        announced_ = false;
      }
      rpc::Policy::Client policy(*transport);
      auto request = policy.remoteLoginRequest();
      request.setSeen(seen);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        base::logWarning("The Policy service did not say who may log in: %ld.",
                         static_cast<long>(answer.status()));
        transport->close();
        co_await delay();
        continue;
      }
      seen = answer.results().getGeneration();
      auto login = answer.results().getLogin();
      if (!login.getEnabled()) {
        stop();
        break;
      }
      limit(login.getTunnels());
      if (key_.empty()) {
        co_await prepare();
      }
      if (!listener_.joinable() && !listen()) {
        co_await delay();
        seen = 0;
        continue;
      }
      if (!announced_) {
        auto announce = policy.serveRemoteLoginRequest();
        announce.setKey(capnp::Data::Reader(key_.data(), key_.size()));
        announced_ = (co_await announce.send()).ok();
      }
    }
    executor_.stop();
  }

  const Bytes &key() const override { return key_; }
  const std::vector<std::string> &environment() const override { return environment_; }

  bool sign(std::span<const uint8_t> data, Bytes &signature) override {
    auto keys = keys_.get();
    if (!keys) {
      return false;
    }
    auto request = keys->client.signRequest();
    request.setKey(capnp::Data::Reader(raw_.data(), raw_.size()));
    request.setData(capnp::Data::Reader(data.data(), data.size()));
    auto answer = request.send().wait();
    if (!answer.ok()) {
      base::logWarning("The key agent did not sign with this computer's key: %ld.",
                       static_cast<long>(answer.status()));
      return false;
    }
    auto made = answer.results().getSignature();
    keys::Writer writer;
    writer.text(kKeyType);
    writer.string({made.begin(), made.size()});
    signature = std::move(writer.bytes);
    return true;
  }

  std::optional<AdmittedKey> admit(std::span<const uint8_t> key) override {
    auto policy = policy_.get();
    if (!policy) {
      return std::nullopt;
    }
    auto request = policy->client.admitRemoteKeyRequest();
    request.setKey(capnp::Data::Reader(key.data(), key.size()));
    auto answer = request.send().wait();
    if (!answer.ok()) {
      return std::nullopt;
    }
    auto admitted = answer.results().getKey();
    return AdmittedKey{admitted.getKey().cStr(), admitted.getName().cStr(),
                       admitted.getProfile().cStr(), admitted.getRun()};
  }

  std::chrono::seconds wait(const Address &address) override {
    std::lock_guard held(lock_);
    return failures_.wait(address, Failures::Clock::now());
  }

  void began(Connection &connection) override {
    base::logInfo("%s logged in from %s.", connection.loggedIn()->name.c_str(),
                  connection.peer().text().c_str());
    {
      std::lock_guard held(lock_);
      failures_.succeeded(connection.peer());
      for (auto &each : connections_) {
        if (&*each->connection == &connection) {
          each->known = true;
        }
      }
    }
    executor_.post([this, session = connection.session()] { executor_.spawn(follow(session)); });
  }

  void ended(Connection &connection) override {
    if (connection.loggedIn()) {
      base::logInfo("%s is no longer logged in from %s.", connection.loggedIn()->name.c_str(),
                    connection.peer().text().c_str());
    } else {
      std::lock_guard held(lock_);
      failures_.failed(connection.peer(), Failures::Clock::now());
    }
    executor_.post([this, session = connection.session()] { forget(session); });
  }

private:
  // A connection and the thread that serves it. `followed` is what the Policy service knows its
  // session by: a connection of its own, which lasts as long.
  struct Served {
    std::unique_ptr<Connection> connection;
    std::thread thread;
    bool known = false;
    std::shared_ptr<base::rpc::Client> followed;
  };

  // Waits until there is a user volume, which holds who may log in and this computer's key.
  base::Async<bool> personChosen() {
    for (;;) {
      auto opened = co_await base::openService(executor_, "vfs");
      if (opened.ok()) {
        base::rpc::Client transport(executor_, opened.handles.service.take(),
                                    rpc::Vfs::kInterfaceId);
        rpc::Vfs::Client vfs(transport);
        transport.start();
        for (uint32_t seen = 0;;) {
          auto request = vfs.userLabelRequest();
          request.setSeen(seen);
          auto answer = co_await request.send();
          if (!answer.ok()) {
            break;
          }
          if (answer.results().getChosen()) {
            transport.stop();
            co_return true;
          }
          seen = answer.results().getGeneration();
        }
        transport.stop();
      }
      co_await delay();
    }
  }

  // Finds this computer's key, or has the key agent make one, waiting for the agent's store to be
  // opened with the person's password, and reads what a session's environment begins with.
  base::Async<bool> prepare() {
    while (raw_.empty()) {
      auto opened = co_await base::openService(executor_, "keys");
      if (opened.ok()) {
        base::rpc::Client transport(executor_, opened.handles.service.take(),
                                    rpc::Keys::kInterfaceId);
        rpc::Keys::Client keys(transport);
        transport.start();
        auto listed = co_await keys.applicationKeysRequest().send();
        if (listed.ok()) {
          for (auto each : listed.results().getKeys()) {
            if ((each.getType() == ::ApplicationKeyType::ED25519) &&
                (each.getLabel() == kKeyLabel)) {
              raw_.assign(each.getKey().begin(), each.getKey().end());
            }
          }
          if (raw_.empty()) {
            auto request = keys.makeApplicationKeyRequest();
            request.setType(::ApplicationKeyType::ED25519);
            request.setLabel(kKeyLabel);
            auto made = co_await request.send();
            if (made.ok()) {
              raw_.assign(made.results().getKey().begin(), made.results().getKey().end());
            }
          }
        }
        transport.stop();
      }
      if (raw_.empty()) {
        base::logWarning("This computer's key could not be had from the key agent.");
        co_await delay();
      }
    }
    keys::Writer writer;
    writer.text(kKeyType);
    writer.string(raw_);
    key_ = std::move(writer.bytes);

    settings::Diagnostic problem;
    if (auto boot = settings::domain::open(settings::Roots{}, "system.boot", problem)) {
      if (const auto *listed = boot->get("initialEnvironment"); listed && listed->isArray()) {
        for (const auto &entry : listed->asArray()) {
          environment_.push_back(entry.asString());
        }
      }
    }
    co_return true;
  }

  base::Async<bool> delay() {
    auto timer = base::Timer::create();
    timer.setAfter(kRetry);
    co_return co_await base::Awaitable(executor_, timer.handle()) == SystemCallError::kSuccess;
  }

  bool listen() {
    for (auto family : {AF_INET, AF_INET6}) {
      auto descriptor = socket(family, SOCK_STREAM, 0);
      sockaddr_storage any{};
      any.ss_family = static_cast<sa_family_t>(family);
      auto size = (family == AF_INET) ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
      (family == AF_INET ? reinterpret_cast<sockaddr_in &>(any).sin_port
                         : reinterpret_cast<sockaddr_in6 &>(any).sin6_port) = htons(kPort);
      int on = 1;
      if ((descriptor < 0) || setsockopt(descriptor, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) ||
          bind(descriptor, reinterpret_cast<const sockaddr *>(&any),
               static_cast<socklen_t>(size)) ||
          ::listen(descriptor, SOMAXCONN)) {
        base::logWarning("Port %u could not be listened on: %s.", unsigned{kPort}, strerror(errno));
        if (descriptor >= 0) {
          ::close(descriptor);
        }
        closeListening();
        return false;
      }
      listening_.push_back(descriptor);
    }
    listener_ = std::thread([this] { accept(); });
    base::logInfo("Other computers can log in.");
    return true;
  }

  void closeListening() {
    for (auto descriptor : listening_) {
      ::close(descriptor);
    }
    listening_.clear();
  }

  // The listener's thread: a connection for each client, until `wake_`.
  void accept() {
    for (;;) {
      pollfd waits[] = {{listening_[0], POLLIN, 0}, {listening_[1], POLLIN, 0}, {wake_, POLLIN, 0}};
      if ((poll(waits, std::size(waits), -1) < 0) && (errno != EINTR)) {
        base::logError("Connections could not be waited for: %s.", strerror(errno));
        return;
      }
      if (waits[2].revents) {
        return;
      }
      for (const auto &wait : {waits[0], waits[1]}) {
        if (wait.revents) {
          welcome(wait.fd);
        }
      }
    }
  }

  void welcome(int listening) {
    sockaddr_storage from{};
    sockaddr_storage to{};
    socklen_t fromSize = sizeof(from);
    socklen_t toSize = sizeof(to);
    auto client = accept4(listening, reinterpret_cast<sockaddr *>(&from), &fromSize, SOCK_NONBLOCK);
    if (client < 0) {
      // Such as one gone already, or one from the internet, which this program may not hear from.
      return;
    }
    std::optional<Address> peer;
    std::optional<Address> local;
    if (!getsockname(client, reinterpret_cast<sockaddr *>(&to), &toSize)) {
      peer = Address::of(reinterpret_cast<const sockaddr *>(&from));
      local = Address::of(reinterpret_cast<const sockaddr *>(&to));
    }
    if (!peer || !local) {
      ::close(client);
      return;
    }

    auto addresses = ownAddresses();
    std::lock_guard held(lock_);
    auto refused = refusal(*peer, *local, addresses, tunnels_);
    auto unknown =
        std::ranges::count(connections_, false, [](const auto &each) { return each->known; });
    auto fromOne = std::ranges::count_if(connections_, [&](const auto &each) {
      return !each->known && (each->connection->peer() == *peer);
    });
    const char *why = (refused == Refusal::Itself)      ? "this computer cannot log in to itself"
                      : (refused == Refusal::NotTunnel) ? "it did not come through a VPN"
                      : addresses.empty()               ? "this computer's addresses are not known"
                      : ((static_cast<size_t>(unknown) >= kMostUnknown) ||
                         (static_cast<size_t>(fromOne) >= kMostUnknownFromOne) ||
                         (connections_.size() >= kMostUnknown + kMostSessions))
                          ? "too many are open"
                          : nullptr;
    if (why) {
      base::logInfo("A connection from %s was refused: %s.", peer->text().c_str(), why);
      ::close(client);
      return;
    }

    auto served = std::make_unique<Served>();
    served->connection = std::make_unique<Connection>(*this, client, *peer, portOf(from), *local,
                                                      portOf(to), newSession());
    auto &connection = *served->connection;
    connections_.push_back(std::move(served));
    connections_.back()->thread = std::thread([&connection] { connection.run(); });
  }

  // A number no other session has, which the Loader marks its programs with.
  uint64_t newSession() {
    for (;;) {
      auto session = (uint64_t{random_()} << 32) | random_();
      if (session && std::ranges::none_of(connections_, [&](const auto &each) {
            return each->connection->session() == session;
          })) {
        return session;
      }
    }
  }

  // Has the Policy service know who is logged in, and ends the session when it says to: when the
  // person ended it or took its key away, or when the service is gone, which leaves nobody to.
  base::Task follow(uint64_t session) {
    auto opened = co_await base::openService(executor_, "policy");
    std::shared_ptr<base::rpc::Client> transport;
    std::string key;
    std::string address;
    {
      std::lock_guard held(lock_);
      auto *served = find(session);
      if (!served) {
        co_return;
      }
      if (!opened.ok()) {
        served->connection->end();
        co_return;
      }
      transport = std::make_shared<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                      rpc::Policy::kInterfaceId);
      served->followed = transport;
      key = served->connection->loggedIn()->key;
      address = served->connection->peer().text();
    }
    transport->start();
    rpc::Policy::Client policy(*transport);
    auto request = policy.remoteSessionRequest();
    request.setKey(key.c_str());
    request.setAddress(address.c_str());
    (void)co_await request.send();
    std::lock_guard held(lock_);
    if (auto *served = find(session)) {
      served->connection->end();
    }
  }

  // Once a connection's thread is done with it.
  void forget(uint64_t session) {
    std::unique_ptr<Served> gone;
    {
      std::lock_guard held(lock_);
      auto found = std::ranges::find_if(
          connections_, [&](const auto &each) { return each->connection->session() == session; });
      if (found == connections_.end()) {
        return;
      }
      gone = std::move(*found);
      connections_.erase(found);
    }
    if (gone->followed) {
      gone->followed->close();
    }
    gone->thread.join();
  }

  // With the lock held.
  Served *find(uint64_t session) {
    for (auto &each : connections_) {
      if (each->connection->session() == session) {
        return each.get();
      }
    }
    return nullptr;
  }

  // Where only VPNs may log in, what came another way ends.
  void limit(bool tunnels) {
    auto addresses = ownAddresses();
    std::lock_guard held(lock_);
    if (tunnels && !tunnels_) {
      for (auto &each : connections_) {
        if (refusal(each->connection->peer(), each->connection->local(), addresses, true) !=
            Refusal::None) {
          each->connection->end();
        }
      }
    }
    tunnels_ = tunnels;
  }

  void stop() {
    if (listener_.joinable()) {
      uint64_t one = 1;
      (void)!write(wake_, &one, sizeof(one));
      listener_.join();
      closeListening();
      base::logInfo("Other computers can no longer log in.");
    }
    std::list<std::unique_ptr<Served>> connections;
    {
      std::lock_guard held(lock_);
      connections.swap(connections_);
    }
    for (auto &each : connections) {
      each->connection->end();
    }
    for (auto &each : connections) {
      each->thread.join();
    }
  }

  base::Executor &executor_;
  Asked<rpc::Policy> policy_;
  Asked<rpc::Keys> keys_;

  // This computer's public key as the agent and as SSH have it, and the environment of what a
  // session starts, none of which changes once anything is served.
  Bytes raw_;
  Bytes key_;
  std::vector<std::string> environment_;
  bool announced_ = false;

  std::vector<int> listening_;
  int wake_;
  std::thread listener_;

  // Guards what follows, which the listener's thread, the connections' and this service's share.
  std::mutex lock_;
  std::list<std::unique_ptr<Served>> connections_;
  Failures failures_;
  bool tunnels_ = false;
  std::random_device random_;
};

class Connected final : public rpc::Ssh::Service {
public:
  base::rpc::Handled started(StartedContext context) override {
    context.reply();
    co_return;
  }
};

class Provided final : public rpc::Provider::Service {
public:
  explicit Provided(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::erase_if(callers_,
                  [](const auto &caller) { return caller->finished() && caller->idle(); });
    callers_.push_back(std::make_unique<rpc::Ssh::Server>(
        executor_, context.paramHandles.client.take(), service_));
    callers_.back()->start();
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Connected service_;
  std::vector<std::unique_ptr<rpc::Ssh::Server>> callers_;
};
} // namespace
} // namespace desktop::ssh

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
    desktop::ssh::Server served(executor);
    desktop::ssh::Provided provided(executor);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();
    executor.spawn(served.run());
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The SSH server stopped: %s.", thrown.what());
    return 1;
  }

  // Remote Login is off, and turning it on starts another.
  return 0;
}
