/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SSH server
 *   SSH Server
 **********************************************************/
#include "../keys/wire.h"
#include "awake.h"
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
#include <base/waiters.h>
#include <bit>
#include <cerrno>
#include <cstring>
#include <ifaddrs.h>
#include <keys.rpc.h>
#include <list>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <network.rpc.h>
#include <open.rpc.h>
#include <open/command.h>
#include <policy.rpc.h>
#include <poll.h>
#include <power.rpc.h>
#include <random>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/store.h>
#include <settings/watcher.h>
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

// Whether the machine stays awake for other computers to log in while it is plugged in.
constexpr const char *kPower = "system.power";
constexpr const char *kAwake = "awakeForRemoteLogin";

// The scope of `ssh` that lets the Open service have terminals in sessions.
constexpr std::string_view kTerminalScope = "terminal";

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
      auto tunnelsOnly = login.getTunnels();
      limit(tunnelsOnly);
      if (key_.empty()) {
        co_await prepare();
      }
      if (!listener_.joinable() && !listen()) {
        co_await delay();
        seen = 0;
        continue;
      }
      co_await announce(!tunnelsOnly);
      if (!awaking_) {
        stayAwake();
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
    if (answer.results().getAdding()) {
      AdmittedKey asked;
      asked.asks = true;
      return asked;
    }
    return admitted(answer.results().getKey());
  }

  void offer(Connection &connection, const Bytes &key) override {
    base::logInfo("%s offers a key for the computer being added.",
                  connection.peer().text().c_str());
    executor_.post(
        [this, session = connection.session(), key] { executor_.spawn(offerKey(session, key)); });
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
          each->used = std::chrono::steady_clock::now();
        }
      }
    }
    executor_.post([this, session = connection.session()] {
      executor_.spawn(follow(session));
      awakeChanged_.notify();
    });
  }

  void used(Connection &connection) override {
    {
      std::lock_guard held(lock_);
      if (auto *served = find(connection.session())) {
        served->used = std::chrono::steady_clock::now();
      }
    }
    executor_.post([this] { awakeChanged_.notify(); });
  }

  void run(Connection &connection, std::string command, SessionTerminal terminal) override {
    base::logInfo("%s runs %s.", connection.loggedIn()->name.c_str(), logged(command).c_str());
    executor_.post([this, session = connection.session(), command = std::move(command),
                    held = std::make_shared<SessionTerminal>(std::move(terminal))] {
      executor_.spawn(runCommand(session, command, std::move(*held)));
    });
  }

  // A second terminal in a session, for the Open service.
  base::Async<SessionTerminal> openTerminal(uint64_t session) {
    struct Answer {
      explicit Answer(base::Executor &executor) : given(executor) {}
      std::optional<SessionTerminal> terminal;
      base::Waiters given;
    };
    auto answer = std::make_shared<Answer>(executor_);
    {
      std::lock_guard held(lock_);
      auto *served = find(session);
      if (!served) {
        co_return SessionTerminal();
      }
      served->connection->openTerminal([this, answer](SessionTerminal terminal) {
        auto held = std::make_shared<SessionTerminal>(std::move(terminal));
        executor_.post([answer, held] {
          answer->terminal = std::move(*held);
          answer->given.notify();
        });
      });
    }
    while (!answer->terminal) {
      co_await answer->given;
    }
    co_return std::move(*answer->terminal);
  }

  void started(uint64_t session, uint32_t terminal, base::Process program) {
    std::lock_guard held(lock_);
    if (auto *served = find(session)) {
      served->connection->started(terminal, std::move(program));
    }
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
  // session by, or before it has one the key the person is asked about: a connection of its own,
  // which lasts as long.
  struct Served {
    std::unique_ptr<Connection> connection;
    std::thread thread;
    bool known = false;

    // When its session was last used, once it has one.
    std::optional<std::chrono::steady_clock::time_point> used;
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

  // Tells the local network that other computers may log in, or no longer does
  // (services/network.md#local-names).
  base::Async<bool> announce(bool may) {
    if (!may) {
      local_.reset();
    }
    if (!may || (local_ && !base::connectionLost(*local_))) {
      co_return true;
    }
    auto opened = co_await base::openService(executor_, "network");
    if (!opened.ok()) {
      base::logWarning("The network service could not be reached: %ld.",
                       static_cast<long>(opened.status()));
      co_return false;
    }
    local_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                 rpc::Network::kInterfaceId);
    local_->start();
    rpc::Network::Client network(*local_);
    auto request = network.announceRequest();
    request.setType("_ssh._tcp");
    request.setPort(kPort);
    auto announced = co_await request.send();
    if (!announced.ok()) {
      base::logWarning("Remote login could not be announced to the local network: %ld.",
                       static_cast<long>(announced.status()));
    }
    co_return announced.ok();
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

  void finish(uint64_t session, uint32_t terminal, int status, std::string text) {
    std::lock_guard held(lock_);
    if (auto *served = find(session)) {
      served->connection->finished(terminal, status, std::move(text));
    }
  }

  // Has the Open service start a client's `run` as itself on the session's terminal, and tells the
  // connection when it has ended. See services/ssh.md#run.
  base::Task runCommand(uint64_t session, std::string command, SessionTerminal terminal) {
    auto number = terminal.number;
    auto words = open::splitCommand(command);
    if (words.empty()) {
      finish(session, number, kExitNotRun << 8, "usage: run <program> [<argument>]...\n");
      co_return;
    }
    auto opened = co_await base::openService(executor_, "open");
    if (!opened.ok()) {
      finish(session, number, kExitNotRun << 8,
             "run: could not reach the Open service: error " +
                 std::to_string(static_cast<long>(opened.status())) + "\n");
      co_return;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.remoteCommandRequest();
    auto arguments = request.initArguments(static_cast<unsigned>(words.size()));
    for (unsigned index = 0; index < arguments.size(); ++index) {
      arguments.set(index, words[index].c_str());
    }
    request.setSession(session);
    request.setType(terminal.type.c_str());
    request.setColor(terminal.color.c_str());
    request.handles.pages = std::move(terminal.pages);
    request.handles.event = std::move(terminal.event);
    auto answer = co_await request.send();
    transport.stop();
    if (!answer.ok()) {
      auto missing = answer.status() == SystemCallError::kNotFound;
      finish(session, number, (missing ? kExitNotFound : kExitNotRun) << 8,
             "run: " + why(words.front(), answer.status()) + "\n");
      co_return;
    }

    auto process = answer.handles.process.take();
    started(session, number, process.duplicate());
    (void)co_await base::Awaitable(executor_, process.handle());
    auto code = 0l;
    (void)process.tryExitCode(&code);
    auto signal = exitSignal(code);
    finish(session, number, signal ? signal : static_cast<int>((code & 0xff) << 8), {});
  }

  // Why `run` could not start `program`.
  static std::string why(const std::string &program, SystemCallError status) {
    switch (status) {
    case SystemCallError::kNotFound:
      return program + ": not found";
    case SystemCallError::kRemote:
      return "Answer this at the computer.";
    default:
      return program + " could not be started: error " + std::to_string(static_cast<long>(status));
    }
  }

  static AdmittedKey admitted(::RemoteKey::Reader key) {
    return {key.getKey().cStr(), key.getName().cStr(), key.getProfile().cStr(), key.getRun()};
  }

  // Opens a connection to the Policy service that lasts as long as `session`'s. Nothing if it has
  // ended, or if the service cannot be reached.
  base::Async<std::shared_ptr<base::rpc::Client>> followedBy(uint64_t session) {
    auto opened = co_await base::openService(executor_, "policy");
    if (!opened.ok()) {
      base::logWarning("The Policy service could not be reached: %ld.",
                       static_cast<long>(opened.status()));
      co_return nullptr;
    }
    std::lock_guard held(lock_);
    auto *served = find(session);
    if (!served) {
      co_return nullptr;
    }
    served->followed = std::make_shared<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                           rpc::Policy::kInterfaceId);
    served->followed->start();
    co_return served->followed;
  }

  // Has the Policy service ask the person about a key whose holder has proved it is theirs, until
  // the client goes, and tells the connection. See services/ssh.md#adding-a-computer.
  base::Task offerKey(uint64_t session, Bytes key) {
    auto transport = co_await followedBy(session);
    std::optional<AdmittedKey> agreed;
    if (transport) {
      std::string address;
      {
        std::lock_guard held(lock_);
        if (auto *served = find(session)) {
          address = served->connection->peer().text();
        }
      }
      rpc::Policy::Client policy(*transport);
      auto request = policy.offerRemoteKeyRequest();
      request.setKey(capnp::Data::Reader(key.data(), key.size()));
      request.setAddress(address.c_str());
      auto answer = co_await request.send();
      if (answer.ok()) {
        agreed = admitted(answer.results().getKey());
      }
      transport->close();
    }
    std::lock_guard held(lock_);
    if (auto *served = find(session)) {
      served->connection->decided(std::move(agreed));
    }
  }

  // Has the Policy service know who is logged in, and ends the session when it says to: when the
  // person ended it or took its key away, or when the service is gone, which leaves nobody to.
  base::Task follow(uint64_t session) {
    if (auto transport = co_await followedBy(session)) {
      std::string key;
      std::string address;
      {
        std::lock_guard held(lock_);
        if (auto *served = find(session)) {
          key = served->connection->loggedIn()->key;
          address = served->connection->peer().text();
        }
      }
      rpc::Policy::Client policy(*transport);
      auto request = policy.remoteSessionRequest();
      request.setKey(key.c_str());
      request.setAddress(address.c_str());
      (void)co_await request.send();
    }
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
    awakeChanged_.notify();
  }

  // Starts holding the machine awake as services/ssh.md#staying-awake says, for as long as this
  // runs.
  void stayAwake() {
    settings::Diagnostic problem;
    store_ = settings::domain::open(settings::Roots{}, kPower, problem);
    if (store_) {
      store_->subscribe(kAwake, [this](std::string_view, const settings::Value *,
                                       const settings::Value *) { awakeChanged_.notify(); });
      watcher_ = std::make_unique<settings::Watcher>(executor_, *store_, settings::Roots{}, kPower);
    } else {
      base::logWarning("The power settings could not be read: %s.", problem.format().c_str());
    }
    awaking_ = true;
    executor_.spawn(followPower());
    executor_.spawn(hold());
  }

  // Follows whether the machine is plugged in, as one without a battery always is.
  base::Task followPower() {
    for (;;) {
      auto opened = co_await base::openService(executor_, "power.status");
      if (opened.ok()) {
        base::rpc::Client transport(executor_, opened.handles.service.take(),
                                    rpc::PowerStatus::kInterfaceId);
        rpc::PowerStatus::Client power(transport);
        transport.start();
        for (uint64_t seen = 0;;) {
          auto status = co_await power.statusRequest().send();
          if (!status.ok()) {
            break;
          }
          plugged_ = !status.results().getAcPresent() || status.results().getAcOnline();
          awakeChanged_.notify();
          auto request = power.watchRequest();
          request.setSeen(seen);
          auto changed = co_await request.send();
          if (!changed.ok()) {
            break;
          }
          seen = changed.results().getCount();
        }
        transport.stop();
        // Whatever was held went with the service.
        held_ = Awake::No;
      }
      co_await delay();
    }
  }

  Awake wanted() {
    const auto *value = store_ ? store_->get(kAwake) : nullptr;
    std::optional<std::chrono::steady_clock::time_point> used;
    {
      std::lock_guard held(lock_);
      for (const auto &each : connections_) {
        used = std::max(used, each->used);
      }
    }
    lastUsed_ = used;
    return awakeFor(plugged_, !value || !value->isBoolean() || value->asBoolean(), used,
                    std::chrono::steady_clock::now());
  }

  base::Task hold() {
    for (;;) {
      auto awake = wanted();
      if (awake == held_) {
        // One held for a session goes once it has not been used for long enough.
        if ((awake == Awake::InUse) && !lapsing_) {
          lapsing_ = true;
          executor_.spawn(lapse());
        }
        co_await awakeChanged_;
        continue;
      }
      // A new hold before the old one goes, so the machine is never left unheld between them.
      hold_ = (awake == Awake::No) ? base::Event() : co_await takeHold(reasonFor(awake));
      held_ = awake;
    }
  }

  base::Task lapse() {
    auto timer = base::Timer::create();
    while (lastUsed_) {
      auto left = std::chrono::ceil<std::chrono::microseconds>(*lastUsed_ + kStaysAwake -
                                                               std::chrono::steady_clock::now());
      if (left.count() <= 0) {
        break;
      }
      timer.setAfter(left);
      co_await base::Awaitable(executor_, timer.handle());
    }
    lapsing_ = false;
    awakeChanged_.notify();
  }

  base::Async<base::Event> takeHold(const char *reason) {
    auto opened = co_await base::openService(executor_, "power.hold");
    if (!opened.ok()) {
      base::logWarning("The machine could not be kept awake: %ld.",
                       static_cast<long>(opened.status()));
      co_return base::Event();
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::PowerHold::kInterfaceId);
    rpc::PowerHold::Client power(transport);
    transport.start();
    auto request = power.holdRequest();
    request.setKind(::HoldKind::MACHINE);
    request.setReason(reason);
    auto answer = co_await request.send();
    transport.stop();
    if (!answer.ok()) {
      base::logWarning("The machine could not be kept awake: %ld.",
                       static_cast<long>(answer.status()));
      co_return base::Event();
    }
    co_return answer.handles.hold.take();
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
    local_.reset();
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

  // What the machine is held awake for, and what that follows from.
  std::unique_ptr<settings::Store> store_;
  std::unique_ptr<settings::Watcher> watcher_;
  base::Waiters awakeChanged_{executor_};
  std::optional<std::chrono::steady_clock::time_point> lastUsed_;
  Awake held_ = Awake::No;
  base::Event hold_;
  bool plugged_ = true;
  bool awaking_ = false;
  bool lapsing_ = false;

  // The connection that announces remote login, for as long as it is open.
  std::unique_ptr<base::rpc::Client> local_;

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
  Connected(Server &server, bool mayTerminal) : server_(server), mayTerminal_(mayTerminal) {}

  base::rpc::Handled started(StartedContext context) override {
    context.reply();
    co_return;
  }

  base::rpc::Handled terminal(TerminalContext context) override {
    if (!mayTerminal_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto opened = co_await server_.openTerminal(context.params().getSession());
    if (opened.opened != SSH_OPENED) {
      context.fail((opened.opened == SSH_IN_USE)   ? SystemCallError::kBusy
                   : (opened.opened == SSH_SILENT) ? SystemCallError::kTimedOut
                                                   : SystemCallError::kNotReady);
      co_return;
    }
    auto results = context.results();
    results.setTerminal(opened.number);
    results.setType(opened.type.c_str());
    results.setColor(opened.color.c_str());
    context.handles.pages = std::move(opened.pages);
    context.handles.event = std::move(opened.event);
    context.reply();
    co_return;
  }

  base::rpc::Handled program(ProgramContext context) override {
    if (!mayTerminal_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    server_.started(context.params().getSession(), context.params().getTerminal(),
                    context.paramHandles.process.take());
    context.reply();
    co_return;
  }

private:
  Server &server_;
  bool mayTerminal_;
};

class Provided final : public rpc::Provider::Service {
public:
  Provided(base::Executor &executor, Server &server) : executor_(executor), served_(server) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::erase_if(callers_, [](const Caller &caller) {
      return caller.server->finished() && caller.server->idle();
    });
    auto mayTerminal = false;
    for (auto scope : context.params().getScopes()) {
      mayTerminal = mayTerminal || (std::string_view(scope.cStr()) == kTerminalScope);
    }
    Caller caller;
    caller.connected = std::make_unique<Connected>(served_, mayTerminal);
    caller.server = std::make_unique<rpc::Ssh::Server>(
        executor_, context.paramHandles.client.take(), *caller.connected);
    caller.server->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

private:
  // The server is declared after what it answers through, so it is destroyed first.
  struct Caller {
    std::unique_ptr<Connected> connected;
    std::unique_ptr<rpc::Ssh::Server> server;
  };

  base::Executor &executor_;
  Server &served_;
  std::vector<Caller> callers_;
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
    desktop::ssh::Provided provided(executor, served);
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
