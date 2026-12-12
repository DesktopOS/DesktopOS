/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sockets
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include "reach.h"
#include "stack.h"

#include <base/channel.h>
#include <base/event.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/vmar.h>
#include <deque>
#include <lwip/err.h>
#include <lwip/ip_addr.h>
#include <memory>
#include <network.capnp.h>
#include <network.rpc.h>
#include <network/socket.h>
#include <vector>

struct tcp_pcb;
struct udp_pcb;

namespace desktop::network {

class Sockets;

// Where `address` leads for the program `reach` describes, from `local`, which may be the
// unspecified address or of the other family, as the interfaces and the tunnels' routes are now.
// See services/network.md#reach.
Destination destinationOf(const ip_addr_t &address, const Reach &reach, const ip_addr_t &local);

// Where the packet lwIP is giving a callback came from: `address` is its source. By the interface
// it arrived on, so a tunnel's route for `address` counts only for what came through that tunnel.
Destination originOf(const ip_addr_t &address);

// What a client is given for one socket: the far end of its channel, its pages and its end of the
// event pair.
struct Handed {
  base::Channel channel;
  base::Pageset pages;
  base::Event event;
};

// One socket: an lwIP TCP or UDP pcb, the pages it shares with its client and the Socket channel it
// serves. Bytes move between the rings and lwIP on this executor, woken by the client's doorbell
// bits and by lwIP's callbacks. The socket stays until its client's channel has closed and its pcb
// has been closed, which for a stream waits for the transmit ring to drain. It reaches only what
// its client's connection may, and its pages are charged to that connection's payer: see
// services/network.md#sockets and #reach.
class Socket : public rpc::Socket::Service, public std::enable_shared_from_this<Socket> {
public:
  // The process that pays for its pages; see Provider.connect. Null for the Loader's own
  // connections, whose sockets the service pays for.
  using Payer = std::shared_ptr<const base::Process>;

  Socket(Sockets &table, std::shared_ptr<const Reach> reach, Payer payer, bool ipv6, bool datagram);
  ~Socket() override;
  Socket(const Socket &) = delete;
  Socket &operator=(const Socket &) = delete;

  // Creates the pages, event and channel, and starts serving. `pcb` is a connection a listener
  // accepted, or null for a new socket, which gets a pcb of its own. Throws when anything cannot be
  // created.
  void start(tcp_pcb *accepted);

  // The client's handles, held until they are given out by Network.socket or Socket.accept.
  Handed &handed() { return handed_; }

  const Reach &reach() const { return *reach_; }

  // The peer of an accepted connection, recorded when it arrived.
  const ip_addr_t &remoteAddress() const { return remoteAddress_; }
  uint16_t remotePort() const { return remotePort_; }

  base::rpc::Handled bind(BindContext context) override;
  base::rpc::Handled connect(ConnectContext context) override;
  base::rpc::Handled listen(ListenContext context) override;
  base::rpc::Handled accept(AcceptContext context) override;
  base::rpc::Handled shutdown(ShutdownContext context) override;
  base::rpc::Handled names(NamesContext context) override;
  base::rpc::Handled setOption(SetOptionContext context) override;
  base::rpc::Handled getOption(GetOptionContext context) override;

  // Ends the connection being made from `local` and `localPort` to `remote` and `remotePort` whose
  // SYN carried `sequence`, failing its connect with `error`, when an ICMP or ICMPv6 Destination
  // Unreachable quotes that SYN. Established connections are left to time out: the error may pass,
  // and Linux too ends a connection on one only during its handshake. The stack's raw ICMP sockets
  // call this.
  static void unreachable(const ip_addr_t &local, uint16_t localPort, const ip_addr_t &remote,
                          uint16_t remotePort, uint32_t sequence, int error);

private:
  static void ended(void *state);
  static err_t received(void *state, tcp_pcb *pcb, pbuf *packet, err_t error);
  static err_t sent(void *state, tcp_pcb *pcb, uint16_t length);
  static void failed(void *state, err_t error);
  static err_t connected(void *state, tcp_pcb *pcb, err_t error);
  static err_t accepted(void *state, tcp_pcb *pcb, err_t error);
  static void receivedDatagram(void *state, udp_pcb *pcb, pbuf *packet, const ip_addr_t *address,
                               uint16_t port);

  base::Task doorbell(std::shared_ptr<Socket> self);

  // Gives a stream pcb this socket's callbacks, or takes them away.
  void attach(tcp_pcb *pcb);
  static void detach(tcp_pcb *pcb);

  // Moves pending received bytes into the receive ring.
  void deliver();
  // Accounts for what the client took from the receive ring.
  void consumed();
  // Moves the transmit ring into lwIP.
  void transmit();
  void transmitStream();
  void transmitDatagrams();

  // Records a failure the client will see, as an errno.
  void fail(int error);
  // The stream's pcb is gone: fails with `error`, and finishes if the client has gone too.
  void lost(int error);

  // Sets the client's bits: `extra`, and the readiness the state implies.
  void notify(uint32_t extra);
  void changeState(uint32_t clear, uint32_t set);

  // The client has gone: drain what it sent, close the pcb, and finish once nothing refers here.
  void close();
  void closeStream();
  void finish();

  // Where `address` leads from this socket, which depends on the address it is bound to.
  Destination destinationFrom(const ip_addr_t &address) const;

  // The endpoint a call names, in this socket's family. False if it is not one.
  bool endpoint(::Socket::Endpoint::Reader from, ip_addr_t &address, uint16_t &port) const;

  // Whether this socket may exchange packets with `address`, which is not this machine's; the
  // first refusal of each kind is logged, naming the scope the program lacks.
  bool reaches(const ip_addr_t &address, Destination destination);

  // Whether `peer`, a socket on this machine, is in this socket's sandbox; the first refusal is
  // logged, naming the port.
  bool besides(const Socket *peer, uint16_t port);

  // Whether a stream from `connector` on this machine may reach `listener`: from the same sandbox,
  // or from a program with network:local to a listener with network:guests. `asking`, one of the
  // two, logs its first refusal.
  static bool joins(const Socket *connector, const Socket *listener, Socket &asking, uint16_t port);

  // Whether this socket may be bound to, or listen at, `address`: loopback, or anywhere with
  // network:local. The first refusal is logged.
  bool exposes(const ip_addr_t &address);

  // Whether a datagram may go to, or come from, `address` and `port`.
  bool sendsTo(const ip_addr_t &address, uint16_t port);
  bool hears(const ip_addr_t &address, uint16_t port);

  Sockets &table_;
  Stack &stack_;
  std::shared_ptr<const Reach> reach_;
  Payer payer_;
  bool ipv6_;
  bool datagram_;

  tcp_pcb *tcp_ = nullptr;
  udp_pcb *udp_ = nullptr;

  base::Pageset pages_;
  base::Vmar mapping_;
  SocketHeader *header_ = nullptr;
  uint8_t *receive_ = nullptr;
  uint8_t *transmit_ = nullptr;
  // Each ring's size, and the indices this service advances, kept here since the client can write
  // the header's copies: the indices are only stored there. The client's own indices are bounded by
  // the ring before they count.
  uint32_t ringSize_ = 0;
  uint32_t receiveHead_ = 0;
  uint32_t transmitTail_ = 0;
  base::Event event_;
  std::unique_ptr<rpc::Socket::Server> server_;
  Handed handed_;

  // Received stream data not yet in the ring, oldest first, and how far into the first chain the
  // ring has taken. Separate chains rather than one, since a pbuf chain's length is 16 bits.
  std::deque<pbuf *> pending_;
  uint16_t pendingOffset_ = 0;
  // The peer ended its stream; the ring reports it once pending data has gone in.
  bool finished_ = false;
  // Receiving was shut down: arriving data is acknowledged and dropped.
  bool receiveShut_ = false;
  // Sending was shut down; the end of the stream follows the transmit ring.
  bool shutdownPending_ = false;
  // The receive ring's tail as last accounted for, which says how far to reopen the window. Never
  // past receiveHead_.
  uint32_t acknowledged_ = 0;

  // Connections a listener accepted and its client has not yet taken, oldest first.
  std::deque<std::shared_ptr<Socket>> backlog_;

  ip_addr_t remoteAddress_{};
  uint16_t remotePort_ = 0;

  bool clientGone_ = false;
  bool ringing_ = false;
  bool removed_ = false;

  // Which refusals have been logged: one bit for each Destination, and one for exposing it.
  uint8_t warned_ = 0;
};

// The order TCP data has arrived in on every connection, as Network.counters reports it.
struct TcpOrder {
  uint64_t gaps = 0;
  uint64_t outOfOrder = 0;
  uint64_t duplicates = 0;
};
const TcpOrder &tcpOrder();

// Every socket the service holds. A socket keeps itself here until it finishes.
class Sockets {
public:
  explicit Sockets(Stack &stack) : stack_(stack) {}

  Stack &stack() { return stack_; }

  // Network.socket: a new socket reaching what `reach` allows and paid for by `payer`, its client's
  // handles in `handed`. Returns an errno-valued error.
  SystemCallError open(std::shared_ptr<const Reach> reach, Socket::Payer payer, bool ipv6,
                       bool datagram, Handed &handed);

  // A socket for a connection a listener accepted, reaching what the listener does and paid for by
  // the listener's payer, or null if it could not be created.
  std::shared_ptr<Socket> adopt(std::shared_ptr<const Reach> reach, Socket::Payer payer, bool ipv6,
                                tcp_pcb *accepted);

  // Drops a finished socket, from a task of its own rather than the caller's frame, since the
  // caller may be the socket's own server loop.
  void remove(Socket *socket);

private:
  base::Task removeLater(Socket *socket);

  Stack &stack_;
  std::vector<std::shared_ptr<Socket>> sockets_;
};
} // namespace desktop::network
