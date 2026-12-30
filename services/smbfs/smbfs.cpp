/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Shares on other machines
 *   Desktop SMB File System
 **********************************************************/
#include "format.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/volume.h>
#include <keys.rpc.h>
#include <map>
#include <memory>
#include <network.capnp.h>
#include <network.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <set>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <smb/agent.h>
#include <smb/status.h>
#include <smb/url.h>
#include <smbfs.capnp.h>
#include <smbfs.rpc.h>
#include <string>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// Connects shares other machines serve and mounts each under /Volumes through Vfs.attach, serving
// it through library/filesystem with a ShareFormat. Programs ask for shares through the `smb`
// service (Shares); the namespace mounts them through `filesystem.smb` (FileSystem). See
// services/smb.md.
namespace desktop::smbfs {
namespace {

constexpr const char *kFileSystemService = "filesystem.smb";

// A connection lost sooner than this after it was made is made again only after a pause, from the
// first to the longest, doubling each time in a row.
constexpr auto kSteadyAfter = std::chrono::seconds(10);
constexpr auto kFirstPause = std::chrono::milliseconds(500);
constexpr auto kLongestPause = std::chrono::seconds(16);

// A session to a server as one user, which every share connected from that server as that user
// uses, as Windows and macOS clients share one connection to a server among its shares; a server
// may drop a connection when another from the same machine logs on. See
// services/smb.md#connecting.
struct Link {
  explicit Link(base::Executor &executor) : logging(executor) {}

  std::shared_ptr<smb::Session> session;

  // When the session's connection was made, and how many in a row were lost soon after.
  base::MonotonicClock::time_point made;
  unsigned quickLosses = 0;

  // Held while the session is replaced, so one share replaces it and the others use the new one.
  base::AsyncMutex logging;

  // What uses the session: the shares mounted through it, and calls under way. The shares are
  // also where its lease breaks go.
  unsigned users = 0;
  std::vector<ShareFormat *> formats;
};

// The key of a server's Link: its host and port, and the user.
std::string linkKey(const smb::Location &location) {
  return location.loginHost() + "/" + location.loginUser();
}

// One share connected and mounted.
struct Mounted {
  std::string source;
  std::string target;
  std::string link;
  bool encrypted = false;
  ShareFormat *format = nullptr;
  std::unique_ptr<filesystem::Volume> volume;

  // Cleared once the namespace withdraws it. Kept rather than destroyed, since a volume's
  // coroutines may still be finishing with it.
  bool active = true;
};

// The shares connected again each time the machine starts, as system.shares lists them (see
// services/smb.md#saved-shares). SmbFs adds those Shares.connect is asked to save, and follows the
// file for changes made in Settings.
class Saved {
public:
  struct Entry {
    std::string url;
    bool encrypt = false;
  };

  Saved(base::Executor &executor, std::function<void()> changed) {
    settings::Diagnostic error;
    store_ = settings::domain::open({}, "system.shares", error);
    if (!store_ || !error.message.empty()) {
      base::logWarning("The saved shares could not be read: %s.", error.format().c_str());
    }
    if (store_) {
      store_->subscribe("",
                        [changed = std::move(changed)](std::string_view, const settings::Value *,
                                                       const settings::Value *) { changed(); });
      watcher_ = std::make_unique<settings::Watcher>(
          executor, *store_, settings::Roots{}, "system.shares",
          [](const settings::Diagnostic &error) {
            base::logWarning("The saved shares were not read again: %s.", error.format().c_str());
          });
    }
  }

  std::vector<Entry> entries() const {
    std::vector<Entry> saved;
    for (const auto &value : list()) {
      const auto *url = value.find("url");
      const auto *encrypt = value.find("encrypt");
      if (url && url->isString()) {
        saved.push_back({url->asString(), encrypt && encrypt->isBoolean() && encrypt->asBoolean()});
      }
    }
    return saved;
  }

  // Adds a share, by the source it is mounted as, unless one is saved for it already.
  bool add(const std::string &source, bool encrypt) {
    if (!store_) {
      return false;
    }
    auto saved = list();
    for (const auto &value : saved) {
      if (const auto *url = value.find("url");
          url && url->isString() && (sourceOf(url->asString()) == source)) {
        return true;
      }
    }
    settings::Value::Object entry;
    entry.emplace_back("url", settings::Value(source));
    if (encrypt) {
      entry.emplace_back("encrypt", settings::Value(true));
    }
    saved.emplace_back(std::move(entry));
    settings::Diagnostic error;
    if (!store_->set("saved", settings::Value(std::move(saved)), error) || !store_->save(error)) {
      base::logWarning("The share %s was not saved: %s.", source.c_str(), error.format().c_str());
      return false;
    }
    return true;
  }

  // The source a share's URL is mounted as: the URL of its server, port, user and share, with no
  // path; empty for a URL naming no share.
  static std::string sourceOf(const std::string &url) {
    smb::Location location;
    if (!smb::parse(url, location) || location.share.empty()) {
      return {};
    }
    location.path.clear();
    return location.url();
  }

private:
  settings::Value::Array list() const {
    const auto *saved = store_ ? store_->get("saved") : nullptr;
    return saved && saved->isArray() ? saved->asArray() : settings::Value::Array{};
  }

  std::unique_ptr<settings::Store> store_;
  std::unique_ptr<settings::Watcher> watcher_;
};

// A saved share that cannot be reached is tried this many times at first, the first after
// kFirstRetry and each after twice the wait before, as the network comes up at boot; then each time
// the network's configuration changes, and every kRetryEvery besides, for a server that was off.
constexpr unsigned kQuickTries = 5;
constexpr auto kFirstRetry = std::chrono::seconds(2);
constexpr auto kRetryEvery = std::chrono::minutes(15);

// Whether connecting failed because the server could not be reached, which waiting may mend.
bool unreachable(smb::Status status) {
  switch (status) {
  case smb::kNameNotResolved:
  case smb::kHostUnreachable:
  case smb::kNetworkUnreachable:
  case smb::kConnectionRefused:
  case smb::kConnectionDisconnected:
  case smb::kConnectionReset:
  case smb::kIoTimeout:
    return true;
  default:
    return false;
  }
}

// What SmbFs holds: the shares it connected and the services it uses.
class Shares {
public:
  explicit Shares(base::Executor &executor)
      : executor_(executor), reaching_(executor), retry_(executor),
        saved_(executor, [this] { connectSaved(); }) {}

  // Connects every saved share not connected or being connected: at startup, and when the saved
  // shares change.
  void connectSaved() {
    for (const auto &entry : saved_.entries()) {
      auto source = Saved::sourceOf(entry.url);
      if (source.empty() || bySource(source) || trying_.count(source)) {
        continue;
      }
      trying_.insert(source);
      executor_.spawn(trySaved(entry, source));
    }
  }

  Mounted *bySource(const std::string &source) {
    for (auto &mounted : mounted_) {
      if (mounted->active && (mounted->source == source)) {
        return mounted.get();
      }
    }
    return nullptr;
  }

  Mounted *byTarget(const std::string &target) {
    for (auto &mounted : mounted_) {
      if (mounted->active && (mounted->target == target)) {
        return mounted.get();
      }
    }
    return nullptr;
  }

  const std::vector<std::unique_ptr<Mounted>> &mounted() const { return mounted_; }

  // Connects the share a URL names and mounts it, as Shares.connect, saving it to be connected
  // again at startup with `save`.
  base::Async<smb::Status> connect(std::string url, bool encrypt, bool save, std::string &target) {
    smb::Location location;
    if (!smb::parse(url, location) || location.share.empty()) {
      co_return smb::kInvalidParameter;
    }
    auto source = Saved::sourceOf(url);
    if (auto *known = bySource(source)) {
      target = known->target;
      if (save) {
        (void)saved_.add(source, encrypt);
      }
      co_return smb::kSuccess;
    }

    // The share uses its server's session from here until it is disconnected, or until this
    // fails.
    auto key = linkKey(location);
    auto link = linkFor(key);
    ++link->users;
    std::shared_ptr<smb::Session> session;
    if (auto status = co_await sessionFor(location, nullptr, session)) {
      (void)co_await release(key, nullptr);
      co_return status;
    }
    std::shared_ptr<smb::Tree> tree;
    if (auto status = co_await session->connect(location.share, encrypt, tree)) {
      (void)co_await release(key, nullptr);
      co_return status;
    }

    auto reconnect = [this, location, encrypt](const ShareFormat::Lost &lost,
                                               std::shared_ptr<smb::Tree> &into) {
      return relogon(location, encrypt, lost, into);
    };
    auto made = std::make_unique<ShareFormat>(executor_, tree, std::move(reconnect), location.share,
                                              "smb:" + location.loginHost() + "/" + location.share);
    auto *format = made.get();
    link->formats.push_back(format);
    auto volume = std::make_unique<filesystem::Volume>(
        executor_, std::move(made), std::make_unique<filesystem::Reader>(executor_));
    volume->copyAlsoFrom([this, key] {
      std::vector<filesystem::Volume *> others;
      for (const auto &each : mounted_) {
        if (each->active && (each->link == key)) {
          others.push_back(each->volume.get());
        }
      }
      return others;
    });
    if (!co_await volume->mount()) {
      (void)co_await tree->disconnect();
      (void)co_await release(key, format);
      co_return smb::kInvalidNetworkResponse;
    }

    // Recorded before the namespace is asked, since it asks this service about the source while
    // it attaches it.
    auto mounted = std::make_unique<Mounted>();
    mounted->source = source;
    mounted->link = key;
    mounted->encrypted = tree->encrypted();
    mounted->format = format;
    mounted->volume = std::move(volume);
    auto *entry = mounted.get();
    mounted_.push_back(std::move(mounted));

    auto attached = co_await attach(source, location.host);
    if (!attached.first) {
      entry->active = false;
      entry->volume->detach();
      (void)co_await format->closeAll();
      (void)co_await format->tree()->disconnect();
      (void)co_await release(key, format);
      co_return attached.second;
    }
    entry->target = attached.first.value();
    target = entry->target;
    auto connection = session->connection();
    base::logInfo(
        "%s is mounted at %s, signed with %s%s.", source.c_str(), target.c_str(),
        smb::name(connection->signing()),
        entry->encrypted
            ? (std::string(" and encrypted with ") + smb::name(connection->cipher())).c_str()
            : "");
    if (save) {
      (void)saved_.add(source, encrypt);
    }
    co_return smb::kSuccess;
  }

  // Unmounts and disconnects the share at a mount point, as Shares.disconnect.
  base::Async<SystemCallError> disconnect(std::string target) {
    auto *mounted = byTarget(target);
    if (!mounted || !co_await reachVfs()) {
      co_return SystemCallError::kNotFound;
    }
    auto source = mounted->source;
    auto *format = mounted->format;

    // Written back first: the namespace withdraws the mount as it would a removed disk's, which
    // discards what is not.
    if (!co_await mounted->volume->flush()) {
      base::logWarning("Writing %s back before disconnecting it failed.", source.c_str());
    }
    auto request = vfs_->detachRequest();
    request.setSource(source.c_str());
    auto answered = co_await request.send();
    if (!answered.ok() && (answered.status() != SystemCallError::kNotFound)) {
      co_return answered.status();
    }
    // The namespace asked for the unmount; one it no longer knew of is withdrawn here.
    if (auto *still = bySource(source)) {
      still->active = false;
      still->volume->detach();
    }
    (void)co_await format->closeAll();
    // The format's, which is another than the one first connected once a lost connection was
    // mended. The session goes with the last share using it.
    (void)co_await format->tree()->disconnect();
    (void)co_await release(mounted->link, format);
    base::logInfo("%s was disconnected from %s.", source.c_str(), target.c_str());
    co_return SystemCallError::kSuccess;
  }

  // The shares holding files that a server lists, as Shares.list.
  base::Async<smb::Status> list(std::string url, std::vector<smb::Share> &into) {
    smb::Location location;
    if (!smb::parse(url, location)) {
      co_return smb::kInvalidParameter;
    }
    // Through the session the server's shares use, if any are connected.
    auto key = linkKey(location);
    ++linkFor(key)->users;
    std::shared_ptr<smb::Session> session;
    if (auto status = co_await sessionFor(location, nullptr, session)) {
      (void)co_await release(key, nullptr);
      co_return status;
    }
    std::vector<smb::Share> listed;
    auto status = co_await session->shares(listed);
    (void)co_await release(key, nullptr);
    into.clear();
    for (auto &share : listed) {
      if (share.disk() && !share.special()) {
        into.push_back(std::move(share));
      }
    }
    co_return status;
  }

  // Checks a password a person typed by logging on with it, and has the key agent keep it once the
  // server accepts it, as Shares.logOn.
  base::Async<smb::Status> logOn(std::string url, std::string password, bool remember) {
    smb::Location location;
    if (!smb::parse(url, location) || location.user.empty() || password.empty()) {
      co_return smb::kInvalidParameter;
    }
    if (!co_await reachKeys()) {
      co_return smb::kAccessDenied;
    }
    // Checked with a session of its own, on the connection the server's shares use if they have a
    // good one, so that no new connection makes the server drop theirs.
    auto key = linkKey(location);
    std::shared_ptr<smb::Connection> connection;
    auto shared = false;
    if (auto found = links_.find(key); (found != links_.end()) && found->second->session &&
                                       !found->second->session->connection()->failure()) {
      connection = found->second->session->connection();
      ++found->second->users;
      shared = true;
    } else if (auto status = co_await smb::Connection::open(executor_, location.host, location.port,
                                                            connection)) {
      co_return status;
    }
    smb::PasswordLogin login(location.loginUser(), password);
    std::shared_ptr<smb::Session> session;
    auto status = co_await connection->logon(login, session);
    if (!status) {
      (void)co_await session->logoff();
    }
    session.reset();
    if (shared) {
      (void)co_await release(key, nullptr);
    } else {
      connection->close();
    }
    if (status) {
      co_return status;
    }
    auto request = keys_->keepPasswordRequest();
    request.setProtocol("smb");
    request.setHost(location.loginHost().c_str());
    request.setPath("");
    request.setUsername(location.loginUser().c_str());
    request.setPassword(password.c_str());
    request.setSession(!remember);
    auto kept = co_await request.send();
    if (!kept.ok()) {
      base::logWarning("The key agent would not keep the login for %s: %ld.",
                       location.loginHost().c_str(), static_cast<long>(kept.status()));
      co_return smb::kAccessDenied;
    }
    co_return smb::kSuccess;
  }

private:
  // Tries a saved share until it is connected, it is no longer saved, or its server refuses it for
  // a reason trying again would not change, such as a password the key agent does not keep (see
  // kQuickTries).
  base::Task trySaved(Saved::Entry entry, std::string source) {
    auto timer = base::Timer::create();
    auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(kFirstRetry);
    unsigned tries = 0;
    for (;;) {
      auto saved = saved_.entries();
      auto still = std::any_of(saved.begin(), saved.end(), [&](const Saved::Entry &held) {
        return Saved::sourceOf(held.url) == source;
      });
      if (!still || bySource(source)) {
        break;
      }
      std::string target;
      auto status = co_await connect(entry.url, entry.encrypt, false, target);
      if (!status) {
        break;
      }
      if (!unreachable(status)) {
        const auto *described = smb::describe(status);
        base::logWarning("The saved share %s could not be connected: %s.", source.c_str(),
                         described ? described : "the server refused it");
        break;
      }
      if (++tries < kQuickTries) {
        timer.setAfter(wait, wait / 4);
        co_await base::Awaitable(executor_, timer.handle());
        wait *= 2;
        continue;
      }
      base::logDebug("%s cannot be reached; it is tried again when the network changes.",
                     source.c_str());
      ++waiting_;
      if (!followingNetwork_) {
        executor_.spawn(followNetwork());
      }
      if (!ticking_) {
        executor_.spawn(tick());
      }
      co_await retry_;
      --waiting_;
      tries = 0;
      wait = std::chrono::duration_cast<std::chrono::milliseconds>(kFirstRetry);
    }
    trying_.erase(source);
  }

  // Wakes the saved shares that could not be reached each time the network's configuration
  // changes, for as long as any waits.
  base::Task followNetwork() {
    followingNetwork_ = true;
    auto opened = co_await base::openService(executor_, "network");
    if (opened.ok()) {
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Network::kInterfaceId);
      rpc::Network::Client network(transport);
      transport.start();
      uint64_t generation = 0;
      while (waiting_) {
        auto request = network.configurationRequest();
        request.setSince(generation);
        auto answered = co_await request.send();
        if (!answered.ok()) {
          break;
        }
        // The first answer is the configuration now, which only names its generation.
        auto first = !generation;
        generation = answered.results().getGeneration();
        if (!first) {
          retry_.notify();
        }
      }
      transport.stop();
    }
    followingNetwork_ = false;
  }

  // Wakes them every kRetryEvery besides, for a server that was off, for as long as any waits.
  base::Task tick() {
    ticking_ = true;
    auto timer = base::Timer::create();
    while (waiting_) {
      timer.setAfter(kRetryEvery, kRetryEvery / 4);
      co_await base::Awaitable(executor_, timer.handle());
      retry_.notify();
    }
    ticking_ = false;
  }

  // Connects a share afresh for its format, when the connection, session or tree it was reached
  // through was lost. The arguments are copied, since the format may ask after this caller's frame
  // is gone.
  base::Async<smb::Status> relogon(smb::Location location, bool encrypt, ShareFormat::Lost lost,
                                   std::shared_ptr<smb::Tree> &into) {
    std::shared_ptr<smb::Session> session;
    if (auto status = co_await sessionFor(location, &lost, session)) {
      co_return status;
    }
    co_return co_await session->connect(location.share, encrypt, into);
  }

  std::shared_ptr<Link> linkFor(const std::string &key) {
    auto &link = links_[key];
    if (!link) {
      link = std::make_shared<Link>(executor_);
    }
    return link;
  }

  // The session to a share's server as its user: the one its other shares use while that is good,
  // or a new one. `lost`, from a share that found its session lost, names that session: one
  // another share has replaced already is not replaced again, and a share whose tree alone went
  // keeps it. Replacing the session closes its connection, from which every share on it then
  // connects again, and a connection a share found lost soon after it was made is made again only
  // after a pause (kSteadyAfter), so a server that keeps losing them is not connected to over and
  // over.
  base::Async<smb::Status> sessionFor(const smb::Location &location, const ShareFormat::Lost *lost,
                                      std::shared_ptr<smb::Session> &into) {
    auto key = linkKey(location);
    auto link = linkFor(key);
    auto held = co_await link->logging.lock();
    auto good = link->session && !link->session->connection()->failure();
    if (good &&
        (!lost || (lost->session != link->session) || (lost->status == smb::kNetworkNameDeleted))) {
      into = link->session;
      co_return smb::kSuccess;
    }
    if (auto replaced = std::exchange(link->session, nullptr)) {
      replaced->connection()->onLeaseBreak(nullptr);
      replaced->connection()->close();
      auto now = base::MonotonicClock::now();
      auto lasted = std::chrono::duration_cast<std::chrono::milliseconds>(now - link->made);
      if (lost && (lasted < kSteadyAfter)) {
        auto pause = std::min<std::chrono::milliseconds>(
            kFirstPause * (1u << std::min(link->quickLosses, 5u)), kLongestPause);
        if (!link->quickLosses) {
          base::logWarning("The connection to %s was lost %lld ms after it was made, as %s "
                           "answered 0x%08x; it is made again more slowly while that goes on.",
                           location.loginHost().c_str(), static_cast<long long>(lasted.count()),
                           lost->doing, static_cast<unsigned>(lost->status));
        }
        ++link->quickLosses;
        auto timer = base::Timer::create();
        timer.setAfter(pause, pause / 4);
        co_await base::Awaitable(executor_, timer.handle());
      } else {
        link->quickLosses = 0;
      }
    }
    std::shared_ptr<smb::Session> session;
    if (auto status = co_await logon(location, session)) {
      co_return status;
    }
    // Released meanwhile by the last share using it, which a share disconnected while it connected
    // again leaves nobody to release this one.
    if (auto current = links_.find(key); (current == links_.end()) || (current->second != link)) {
      session->connection()->close();
      co_return smb::kNetworkNameDeleted;
    }
    link->session = session;
    link->made = base::MonotonicClock::now();
    hearBreaks(link, *session->connection());
    into = std::move(session);
    co_return smb::kSuccess;
  }

  // Gives each lease break the session's connection hears to the share whose lease it is, or, for a
  // key none of them has, to one of them to answer as it is.
  static void hearBreaks(const std::shared_ptr<Link> &link, smb::Connection &connection) {
    const auto *from = &connection;
    connection.onLeaseBreak(
        [held = std::weak_ptr<Link>(link), from](const smb::LeaseBreak &broken) {
          auto link = held.lock();
          if (!link) {
            return;
          }
          ShareFormat *answering = nullptr;
          for (auto *format : link->formats) {
            if (format->tree()->session()->connection().get() != from) {
              continue;
            }
            if (format->leases(broken.key)) {
              answering = format;
              break;
            }
            if (!answering) {
              answering = format;
            }
          }
          if (answering) {
            answering->leaseBroken(from, broken);
          }
        });
  }

  // Ends a use of a server's session: a share's, which no longer hears its lease breaks, or a
  // call's. The last use logs off and closes the connection.
  base::Async<bool> release(const std::string &key, ShareFormat *format) {
    auto found = links_.find(key);
    if (found == links_.end()) {
      co_return false;
    }
    std::erase(found->second->formats, format);
    if (--found->second->users) {
      co_return true;
    }
    auto link = std::move(found->second);
    links_.erase(found);
    if (link->session) {
      auto connection = link->session->connection();
      connection->onLeaseBreak(nullptr);
      if (!connection->failure()) {
        (void)co_await link->session->logoff();
      }
      connection->close();
    }
    co_return true;
  }

  base::Async<smb::Status> logon(const smb::Location &location,
                                 std::shared_ptr<smb::Session> &into) {
    if (!co_await reachKeys()) {
      co_return smb::kAccessDenied;
    }
    std::shared_ptr<smb::Connection> connection;
    if (auto status =
            co_await smb::Connection::open(executor_, location.host, location.port, connection)) {
      co_return status;
    }
    smb::AgentLogin login(*keys_, location.loginHost(), location.loginUser());
    auto status = co_await connection->logon(login, into);
    if (status) {
      connection->close();
    }
    co_return status;
  }

  // Asks the namespace to mount a source, answering where or why not.
  base::Async<std::pair<std::optional<std::string>, smb::Status>> attach(const std::string &source,
                                                                         const std::string &host) {
    if (!co_await reachVfs()) {
      co_return std::make_pair(std::nullopt, smb::kInsufficientResources);
    }
    auto request = vfs_->attachRequest();
    request.setService(kFileSystemService);
    request.setSource(source.c_str());
    request.setQualifier(host.c_str());
    auto answered = co_await request.send();
    if (!answered.ok()) {
      base::logError("The namespace would not mount %s: %ld.", source.c_str(),
                     static_cast<long>(answered.status()));
      co_return std::make_pair(std::nullopt, (answered.status() == SystemCallError::kExists)
                                                 ? smb::kObjectNameCollision
                                                 : smb::kInsufficientResources);
    }
    co_return std::make_pair(std::optional<std::string>(answered.results().getTarget().cStr()),
                             smb::kSuccess);
  }

  // Opens a service once, serialized so two callers do not both open it.
  template <typename Client>
  base::Async<bool> reach(const char *name, std::unique_ptr<base::rpc::Client> &transport,
                          std::unique_ptr<Client> &client, uint64_t interface) {
    auto held = co_await reaching_.lock();
    if (transport && !transport->finished()) {
      co_return true;
    }
    auto opened = co_await base::openService(executor_, name);
    if (!opened.ok()) {
      base::logError("Opening %s failed: %ld.", name, static_cast<long>(opened.status()));
      co_return false;
    }
    client.reset();
    transport =
        std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(), interface);
    client = std::make_unique<Client>(*transport);
    transport->start();
    co_return true;
  }

  base::Async<bool> reachKeys() {
    co_return co_await reach("keys", keysTransport_, keys_, rpc::Keys::kInterfaceId);
  }
  base::Async<bool> reachVfs() {
    co_return co_await reach("vfs", vfsTransport_, vfs_, rpc::Vfs::kInterfaceId);
  }

  base::Executor &executor_;
  base::AsyncMutex reaching_;
  std::unique_ptr<base::rpc::Client> keysTransport_;
  std::unique_ptr<rpc::Keys::Client> keys_;
  std::unique_ptr<base::rpc::Client> vfsTransport_;
  std::unique_ptr<rpc::Vfs::Client> vfs_;
  std::vector<std::unique_ptr<Mounted>> mounted_;

  // The sessions shares use, one per server and user (linkKey). Shared with whatever is connecting
  // through one, which may outlive its last use.
  std::map<std::string, std::shared_ptr<Link>> links_;

  // Saved shares being tried, by source; those waiting for the network to change, and what wakes
  // them.
  std::set<std::string> trying_;
  unsigned waiting_ = 0;
  bool followingNetwork_ = false;
  bool ticking_ = false;
  base::Waiters retry_;
  Saved saved_;
};

// What the namespace mounts shares through.
class FileSystemService final : public rpc::FileSystem::Service {
public:
  explicit FileSystemService(Shares &shares) : shares_(shares) {}

  base::rpc::Handled probe(ProbeContext context) override {
    auto *mounted = shares_.bySource(context.params().getSource().cStr());
    context.results().setRecognised(mounted != nullptr);
    if (mounted) {
      context.results().setLabel(mounted->volume->label().c_str());
      context.results().setIdentifier(mounted->volume->identifier().c_str());
      context.results().setFormat("smb");
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled mount(MountContext context) override {
    auto *mounted = shares_.bySource(context.params().getSource().cStr());
    if (!mounted) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (context.params().getReadOnly()) {
      mounted->volume->restrict();
    }
    context.results().setLabel(mounted->volume->label().c_str());
    context.results().setIdentifier(mounted->volume->identifier().c_str());
    context.results().setReadOnly(mounted->volume->readOnly());
    context.results().setFormat("smb");
    context.handles.root = base::Channel(mounted->volume->serveRoot());
    context.reply();
    co_return;
  }

  base::rpc::Handled space(SpaceContext context) override {
    auto *mounted = shares_.bySource(context.params().getSource().cStr());
    filesystem::Space room;
    if (!mounted) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!co_await mounted->volume->space(room)) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    context.results().setBlockSize(room.blockSize);
    context.results().setTotalBlocks(room.totalBlocks);
    context.results().setFreeBlocks(room.freeBlocks);
    context.reply();
    co_return;
  }

  base::rpc::Handled flush(FlushContext context) override {
    auto *mounted = shares_.bySource(context.params().getSource().cStr());
    if (!mounted) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!co_await mounted->volume->flush()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled unmount(UnmountContext context) override {
    auto *mounted = shares_.bySource(context.params().getSource().cStr());
    if (!mounted) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    mounted->active = false;
    mounted->volume->detach();
    context.reply();
    co_return;
  }

  base::rpc::Handled snapshots(SnapshotsContext context) override {
    context.results().initSnapshots(0);
    context.reply();
    co_return;
  }

  base::rpc::Handled snapshot(SnapshotContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  base::rpc::Handled forget(ForgetContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

private:
  Shares &shares_;
};

// What a program asks for shares through.
class SharesService final : public rpc::Shares::Service {
public:
  SharesService(base::Executor &executor, Shares &shares) : executor_(executor), shares_(shares) {}

  // The program has gone, so nothing is looked for on its behalf.
  void ended() {
    ended_ = true;
    if (network_) {
      network_->close();
    }
  }

  base::rpc::Handled connect(ConnectContext context) override {
    std::string target;
    auto status =
        co_await shares_.connect(context.params().getUrl().cStr(), context.params().getEncrypt(),
                                 context.params().getSave(), target);
    if (status == smb::kInvalidParameter) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    context.results().setStatus(status);
    context.results().setTarget(target.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled disconnect(DisconnectContext context) override {
    auto status = co_await shares_.disconnect(context.params().getTarget().cStr());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled connected(ConnectedContext context) override {
    std::vector<const Mounted *> active;
    for (const auto &mounted : shares_.mounted()) {
      if (mounted->active && !mounted->target.empty()) {
        active.push_back(mounted.get());
      }
    }
    auto list = context.results().initShares(static_cast<unsigned>(active.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list[index].setSource(active[index]->source.c_str());
      list[index].setTarget(active[index]->target.c_str());
      list[index].setEncrypted(active[index]->encrypted);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled list(ListContext context) override {
    std::vector<smb::Share> listed;
    auto status = co_await shares_.list(context.params().getUrl().cStr(), listed);
    if (status == smb::kInvalidParameter) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    context.results().setStatus(status);
    auto shares = context.results().initShares(static_cast<unsigned>(listed.size()));
    for (unsigned index = 0; index < shares.size(); ++index) {
      shares[index].setName(listed[index].name.c_str());
      shares[index].setRemark(listed[index].remark.c_str());
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled logOn(LogOnContext context) override {
    auto params = context.params();
    auto status = co_await shares_.logOn(params.getUrl().cStr(), params.getPassword().cStr(),
                                         params.getRemember());
    if (status == smb::kInvalidParameter) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    context.results().setStatus(status);
    context.reply();
    co_return;
  }

  base::rpc::Handled servers(ServersContext context) override {
    // A connection of the program's own, since the network service looks for as long as it lasts.
    if (!network_ || base::connectionLost(*network_)) {
      auto opened = co_await base::openService(executor_, "network");
      if (!opened.ok() || ended_) {
        context.fail(opened.ok() ? SystemCallError::kCanceled : opened.status());
        co_return;
      }
      network_ = std::make_shared<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                     rpc::Network::kInterfaceId);
      network_->start();
    }

    auto transport = network_;
    rpc::Network::Client network(*transport);
    auto request = network.servicesRequest();
    request.setType("_smb._tcp");
    request.setSince(context.params().getSince());
    auto answered = co_await request.send();
    if (!answered.ok()) {
      context.fail(answered.status());
      co_return;
    }
    context.results().setGeneration(answered.results().getGeneration());
    auto found = answered.results().getServices();
    auto servers = context.results().initServers(found.size());
    for (unsigned index = 0; index < servers.size(); ++index) {
      std::string address = found[index].getHost().cStr();
      if (found[index].getPort() != smb::kDefaultPort) {
        address += ":" + std::to_string(found[index].getPort());
      }
      servers[index].setName(found[index].getName());
      servers[index].setAddress(address);
    }
    context.reply();
  }

private:
  base::Executor &executor_;
  Shares &shares_;
  std::shared_ptr<base::rpc::Client> network_;
  bool ended_ = false;
};

// Answers the Loader's Provider.connect for both services: the namespace's FileSystem channel for
// filesystem.smb, and a Shares channel for smb.
class Provider final : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, Shares &shares)
      : executor_(executor), files_(shares), shares_(shares) {}

  struct Caller {
    Caller(Provider &provider, Shares &shares)
        : provider(provider), service(provider.executor_, shares) {}
    Provider &provider;
    SharesService service;
    std::unique_ptr<rpc::Shares::Server> server;
  };

  base::rpc::Handled connect(ConnectContext context) override {
    std::string_view service = context.params().getService().cStr();
    if (service == kFileSystemService) {
      auto server = std::make_unique<rpc::FileSystem::Server>(
          executor_, context.paramHandles.client.take(), files_);
      server->start();
      fileSystems_.push_back(std::move(server));
    } else {
      auto caller = std::make_unique<Caller>(*this, shares_);
      caller->server = std::make_unique<rpc::Shares::Server>(
          executor_, context.paramHandles.client.take(), caller->service);
      caller->server->onEnded(
          [](void *state) {
            auto &ended = *static_cast<Caller *>(state);
            ended.service.ended();
            ended.provider.scheduleReap();
          },
          caller.get());
      caller->server->start();
      callers_.push_back(std::move(caller));
    }
    context.reply();
    co_return;
  }

private:
  // Destroys the Shares connections whose callers have gone; each `smb` command makes one.
  void scheduleReap() {
    if (!reaping_) {
      reaping_ = true;
      executor_.spawn(reap());
    }
  }

  base::Task reap() {
    reaping_ = false;
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle();
    });
    co_return;
  }

  base::Executor &executor_;
  FileSystemService files_;
  Shares &shares_;
  std::vector<std::unique_ptr<rpc::FileSystem::Server>> fileSystems_;
  std::vector<std::unique_ptr<Caller>> callers_;
  bool reaping_ = false;
};
} // namespace
} // namespace desktop::smbfs

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();
  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::smbfs::Shares shares(executor);
  desktop::smbfs::Provider answering(executor, shares);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  // SmbFs starts at boot to connect the saved shares again (services/smb.md#saved-shares).
  shares.connectSaved();
  executor.run();
  desktop::base::logError("SmbFs's loop ended, which it should not have.");
  return 1;
}
