/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's sockets to the host
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include "../agent.h"
#include "virtio.h"
#include <atomic>
#include <base/system/handle.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace desktop::machines::monitor::virtio {

// vsock, the guest's stream sockets to the host, which carry the agent's protocol
// (services/machines/agent.md). The agent connects to the host's control port and says it is
// ready, and each session's channel, a stream of bytes from a caller of Machines.run, is connected
// to its command port.
//
// A thread of its own moves bytes between the sessions' channels and the guest, waiting on a port
// for the channels and for what the processors' threads tell it. Each direction holds at most
// kBuffer bytes, and the credit each side gives the other stops it there: a caller that does not
// read holds up the command's output in the guest, and a command that does not read holds up the
// caller's writes.
class Sockets : public Device {
public:
  Sockets(Memory &memory, std::function<void()> raise, std::mutex &lock);
  ~Sockets() override;

  // Starts the thread.
  SystemCallError start();

  // A session's channel, connected to the agent once it is ready. From any thread.
  void add(ChannelHandle session);

  // How many sessions are open, and since when there have been none, in the monotonic clock's
  // nanoseconds.
  uint32_t sessions() const { return sessions_.load(); }
  uint64_t idleSince() const { return idleSince_.load(); }

  // Sends the agent a message on its control connection, and says whether it could: not before the
  // agent is ready. Under the machine's lock.
  bool tell(const std::string &message);

  // Called under the machine's lock with each message the agent sends on its control connection
  // but Hello.
  std::function<void(agent::Type type, std::string_view payload)> listener;

  // The name of the user commands run as, which the agent is told after the time. Set before start.
  std::string user;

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

    // The control connection's messages.
    agent::Framer framer;
  };

  static uint64_t keyOf(uint32_t hostPort, uint32_t guestPort) {
    return (uint64_t{hostPort} << 32) | guestPort;
  }

  void receive(const Header &header, const uint8_t *payload, size_t size);
  void control(Connection &connection, const uint8_t *payload, size_t size);
  void connect(ChannelHandle session);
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

  std::mutex &lock_;
  std::map<uint64_t, std::unique_ptr<Connection>> connections_;
  std::map<uint64_t, Connection *> byId_;
  std::vector<Header> replies_;
  std::vector<ChannelHandle> waiting_;
  std::vector<uint8_t> packet_;
  bool ready_ = false;
  uint32_t nextPort_ = 1u << 16;
  uint64_t nextId_ = 1;
  uint64_t started_ = 0;

  PortHandle port_;
  std::atomic<bool> woken_ = false;
  std::thread thread_;
  std::atomic<uint32_t> sessions_ = 0;
  std::atomic<uint64_t> idleSince_ = 0;
};
} // namespace desktop::machines::monitor::virtio
