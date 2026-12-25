/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's sockets to the host
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "../agent.h"
#include "virtio.h"
#include <atomic>
#include <base/system/handle.h>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <vector>

namespace desktop::vms::worker::virtio {

// What a session's far end is (VmHost.next), and so which of the agent's ports it is for.
enum class Session : uint8_t { kCommand, kFiles, kDocker, kServer, kController };

// vsock, the guest's stream sockets to the host, which carry the agent's protocol
// (services/vms/agent.md). The agent connects to the host's control port and says it is
// ready, and each session's channel, a stream of bytes from a caller of VmManager.run, is connected
// to its command port. When Linux may use the network, the agent connects to the relay port for
// each connection a program in Linux makes elsewhere, which is made with a socket of the host's,
// and asks on the control connection for the names Linux looks up, which the host resolves. The
// agent says which TCP ports Linux's servers listen on, the host listens on loopback at each, and
// each connection it takes is passed to the agent's forward port
// (services/vms.md#the-network). A files session's channel, which VmManager reads
// Linux's files through, is connected to the agent's files port
// (services/vms.md#linux-files-on-the-host), and a Docker session's, a program's connection to
// Docker's socket, to its Docker port, where each end's shutdown is carried to the other
// (services/vms.md#docker). A game controller's channel, whose other end the worker's main thread
// has, is connected to the agent's controller port (services/vms.md#game-controllers). The window
// bridge connects to a port of its own, and a channel to that connection goes to the worker's main
// thread (services/vms/bridge.md).
//
// A thread of its own moves bytes between the sessions' channels or the host's sockets and the
// guest, waiting on a port for them and for what the processors' threads tell it. Each direction
// holds at most kBuffer bytes, and the credit each side gives the other stops it there: a caller
// that does not read holds up the command's output in the guest, and a command that does not read
// holds up the caller's writes. What can wait on the network service, opening, connecting,
// listening, accepting, shutting and closing a socket, is done outside the machine's lock, and
// lookups on threads of their own.
class Sockets : public Device {
public:
  Sockets(Memory &memory, std::function<void()> raise, std::mutex &lock);
  ~Sockets() override;

  // Starts the thread.
  SystemCallError start();

  // A session's channel, connected to the agent once it is ready, at the port for its kind; for a
  // server's connection, to `port` in Linux, over IPv6 if `ipv6`. From any thread.
  void add(ChannelHandle session, Session kind, uint32_t port = 0, bool ipv6 = false);

  // The ports Linux's servers listen on. Under the machine's lock.
  std::vector<uint32_t> ports() const { return {ports_.begin(), ports_.end()}; }

  // How many sessions and connections to Linux's servers are open, counting running containers as
  // one and open windows and tray icons as one, and since when there have been none and nothing was
  // sent on a files session, in the monotonic clock's nanoseconds. A files session is not counted:
  // what is sent on it counts as using the guest when it is sent. Nor is a game controller's.
  uint32_t sessions() const { return sessions_.load(); }

  // Whether a container runs, as the agent's Containers says, and whether a program in Linux has a
  // window open or an icon on the bar, which each count as a session. Under the machine's lock.
  void containers(bool running) { use(containers_, running); }
  void windows(bool open) { use(windows_, open); }
  uint64_t idleSince() const { return idleSince_.load(); }

  // Counts what has been sent on files sessions, either way, so that whoever is about to pause the
  // guest can tell whether something was meanwhile.
  uint64_t activity() const { return activity_.load(); }

  // Sends the agent a message on its control connection, and says whether it could: not before the
  // agent is ready. Under the machine's lock.
  bool tell(const std::string &message);

  // Whether Linux has only connections a saved guest can do without: the agent's control
  // connection and the window bridge's, which are made again from Linux, files sessions, which
  // VmManager makes again, and game controllers', which are unplugged and plugged in again. Under
  // the machine's lock. A guest saved with others has them reset as it resumes.
  bool saveable() const;
  bool save(Saved &saved) override;
  bool load(Loaded &loaded) override;

  // Once a loaded guest's processors are made, and before they run: tells Linux that every
  // connection it had has gone, as it has, which has the agent connect again, and listens where
  // Linux's servers did. Under the machine's lock.
  void resumed();

  // Has the agent's next Hello answered with Save in place of what lets it go on, which answer
  // then sends: once the guest has been saved, or has not been. Set before the guest starts.
  bool saveFirst = false;

  // Sends the agent what follows its Hello, and connects the sessions waiting: for a resumed guest
  // the host's randomness, then the time, the time zone, Prepare, the network and the user. Under
  // the machine's lock.
  void answer();

  // Called under the machine's lock with each message the agent sends on its control connection
  // but Hello.
  std::function<void(agent::Type type, std::string_view payload)> listener;

  // Called under the machine's lock with the far end of a channel to a connection the window bridge
  // made, which takes it. Without it the bridge is refused.
  std::function<void(ChannelHandle channel)> bridged;

  // Called under the machine's lock with the far end of a channel to a connection the agent made
  // for a command of the host's, which takes it and counts as a session. Without it such a command
  // is refused.
  std::function<void(ChannelHandle channel)> commanded;

  // The name of the user commands run as, which the agent is told after the time. Set before start.
  std::string user;

  // The Zone message, which the agent is sent after the time. Under the machine's lock once the
  // guest has started.
  std::string zone;

  // What Linux may reach, as Network's flags (agent::kReachLocal and kReachInternet), which the
  // agent is told after the time. Zero leaves Linux without the network. Set before start.
  uint32_t network = 0;

  // Called without the lock, on the sockets' thread, once a connection to a server in Linux has
  // been counted, or after the host sent something on a files session: a paused guest is resumed.
  // Set before start.
  std::function<void()> wanted;

protected:
  void notified(unsigned queue) override;
  void reset() override;
  uint32_t configuration(uint64_t offset, unsigned size) override;

private:
  struct [[gnu::packed]] Header {
    uint64_t sourceCid;
    uint64_t destinationCid;
    uint32_t sourcePort;
    uint32_t destinationPort;
    uint32_t length;
    uint16_t type;
    uint16_t operation;
    uint32_t flags;
    // The room the sender has for the connection, and how much of what it was sent it has passed
    // on: the credit it gives.
    uint32_t buffer;
    uint32_t forwarded;
  };
  static_assert(sizeof(Header) == 44);

  struct Connection {
    uint64_t id = 0;
    uint32_t hostPort = 0;
    uint32_t guestPort = 0;
    bool control = false;
    bool open = false;

    // The guest's credit, and what has been sent to it.
    uint32_t peerBuffer = 0;
    uint32_t peerForwarded = 0;
    uint32_t sent = 0;

    // What the guest sent, what of it has been passed on, and what the guest was last told.
    uint32_t received = 0;
    uint32_t forwarded = 0;
    uint32_t reported = 0;

    std::string toGuest;
    std::string toHost;

    // The host will send nothing more, and the guest has been told so.
    bool hostEnded = false;
    bool shutdownSent = false;
    // The guest will send nothing more.
    bool guestEnded = false;

    // A session's.
    ChannelHandle channel;
    bool reading = false;
    bool writing = false;

    // The control connection's messages, or a relay's Connect and datagrams.
    agent::Framer framer;

    // A relay's: one connection a program in Linux made elsewhere, the host's socket for it and
    // the event its readiness is on, once it has been asked for, and while the host connects.
    bool relay = false;
    bool asked = false;
    bool connecting = false;
    uint32_t protocol = 0;
    int socket = -1;
    EventHandle readiness;
    bool socketReading = false;
    bool socketWriting = false;
    // The host's socket was shut for sending.
    bool shut = false;
    // A connection to a server in Linux, which the host took and counts as a session.
    bool incoming = false;

    // A session's kind: a files session is not counted as a session, and a Docker session or a
    // server's connection carries shutdowns both ways, the guest's as an empty message once it has
    // the rest.
    Session kind = Session::kCommand;
    bool files = false;
    bool markSent = false;

    // The window bridge's, which is not counted as a session: the windows it opens are.
    bool bridge = false;

    // Whether it is counted as a session, which holds the guest in use.
    bool counts() const {
      return incoming ||
             (!control && !relay && !bridge && !files && (kind != Session::kController));
    }
  };

  // A host socket listening on loopback at a port a server in Linux listens on, made outside the
  // lock.
  struct Listener {
    uint64_t id = 0;
    uint32_t port = 0;
    int family = AF_INET;
    int socket = -1;
    EventHandle readiness;
    int error = 0;
  };

  // A connection a listener took, outside the lock.
  struct Accepted {
    uint64_t listener = 0;
    uint32_t port = 0;
    int family = AF_INET;
    int socket = -1;
    EventHandle readiness;
  };

  // A host socket for a relay, made outside the lock: where it goes, then what came of it.
  struct Opening {
    uint64_t id = 0;
    uint32_t protocol = 0;
    sockaddr_storage address = {};
    socklen_t length = 0;
    int socket = -1;
    EventHandle readiness;
    int error = 0;
  };

  // A lookup Linux asked for on the control connection.
  struct Question {
    agent::Type type;
    std::string message;
  };

  static uint64_t keyOf(uint32_t hostPort, uint32_t guestPort) {
    return (uint64_t{hostPort} << 32) | guestPort;
  }

  // The keys the relay's waits are bound with: a connection's ID and what it waits for.
  enum Waiting : uint64_t { kChannelReadable, kChannelWritable, kSocketReadable, kSocketWritable };

  void answer(Connection &connection);
  void receive(const Header &header, const uint8_t *payload, size_t size);
  void control(Connection &connection, const uint8_t *payload, size_t size);
  struct Given {
    ChannelHandle session;
    Session kind = Session::kCommand;
    uint32_t port = 0;
    bool ipv6 = false;
  };
  void connect(const Given &given);

  // Counts as a session while `holds`, which it keeps in `held`.
  void use(bool &held, bool holds);

  // A connection the guest asked for, which is answered.
  Connection &admit(const Header &header);

  // Something was sent on a files session: the guest is not idle, and is resumed if the host sent
  // it.
  void touched(bool byHost);
  void remove(Connection &connection);
  Header headerFor(Connection &connection, uint16_t operation, uint32_t flags = 0);
  void refuse(const Header &packet);
  void credit(Connection &connection);

  // Fills the guest's buffers with what is waiting for it.
  void deliver();

  void relay();
  void serve(Connection &connection);
  void watch(Connection &connection, bool write);
  void wake();

  // A relay's.
  void request(Connection &connection);
  void opened(Opening &opening);
  void serveRelay(Connection &connection);
  void watchSocket(Connection &connection, bool write);
  void fail(Connection &connection);
  static void open(Opening &opening);

  // Lookups, answered on the control connection by threads of their own.
  void ask(agent::Type type, std::string_view message);
  void resolve();

  // Linux's servers: the ports Listening names, a listener opened or a connection taken outside
  // the lock, and the listeners closed when the agent goes.
  void listen(std::string_view message);
  void listened(Listener &listener);
  void forward(Accepted &accepted);
  void watchListener(Listener &listener);
  void closeListeners(const std::set<uint32_t> &kept);
  static void open(Listener &listener);
  static void accept(const Listener &listener, std::vector<Accepted> &accepted);

  std::mutex &lock_;
  std::map<uint64_t, std::unique_ptr<Connection>> connections_;
  std::map<uint64_t, Connection *> byId_;
  std::vector<Header> replies_;
  // Sessions given before the agent was ready.
  std::vector<Given> waiting_;
  // Whether the agent last said a container runs, and whether Linux has windows open.
  bool containers_ = false;
  bool windows_ = false;
  std::vector<uint8_t> packet_;
  // What a relay reads from the host's socket into.
  std::vector<uint8_t> received_;
  bool ready_ = false;
  // Whether the guest was loaded from a saved one, until the agent is given the host's
  // randomness, and whether the agent has said Hello since the worker started.
  bool resumed_ = false;
  bool helloed_ = false;
  // The host's port for the next connection to Linux. A guest saved goes on from it once resumed:
  // the agent may not have closed the connections that ended yet, and Linux refuses one between
  // the same ports.
  uint32_t nextPort_ = 1u << 16;
  uint64_t nextId_ = 1;
  uint64_t started_ = 0;

  // What the relay thread does outside the lock: hosts' sockets to open, then those opened, and
  // sockets to shut for sending and to close.
  std::vector<Opening> opening_;
  std::vector<Opening> opened_;
  std::vector<int> shutting_;
  std::vector<int> closing_;

  // The ports Linux's servers listen on, the host's listeners for them, and those to open, by ID,
  // and with connections to take, outside the lock.
  std::set<uint32_t> ports_;
  std::map<uint64_t, Listener> listeners_;
  std::vector<Listener> listening_;
  std::vector<Listener> accepting_;

  // Lookups waiting for a thread, and how many threads there are and how many wait for one.
  std::mutex questionsLock_;
  std::condition_variable asked_;
  std::deque<Question> questions_;
  unsigned resolvers_ = 0;
  unsigned idleResolvers_ = 0;

  PortHandle port_;
  std::atomic<bool> woken_ = false;
  std::thread thread_;
  std::atomic<uint32_t> sessions_ = 0;
  std::atomic<uint64_t> idleSince_ = 0;
  std::atomic<uint64_t> activity_ = 0;

  // The host sent something on a files session since the relay thread last called wanted.
  bool wantedByFiles_ = false;
};
} // namespace desktop::vms::worker::virtio
