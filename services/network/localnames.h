/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Names on the local network
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include "messages.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <network/address.h>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::network {

// Names machines on the same link give each other with no server: multicast DNS (RFC 6762) and
// service discovery over it (RFC 6763). It answers for this machine's name and the services
// announced on it, finds the addresses of others' names, and finds the services others announce.
//
// Kept free of lwIP, clocks and threads so the host test can drive it: messages that arrived are
// given to received(), those to send go to `send`, and run() does what is due and says when more
// will be. See services/network.md#local-names.
class LocalNames {
public:
  // Microseconds on the monotonic clock.
  using Time = uint64_t;
  static constexpr Time kNever = UINT64_MAX;

  static constexpr uint16_t kPort = 5353;

  // An interface on a link with other machines, and this machine's addresses on it. Messages are
  // sent on it over each family it has an address of.
  struct Link {
    unsigned index = 0;
    std::vector<Address> addresses;

    bool has(bool ipv6) const;
    bool operator==(const Link &) const = default;
  };

  struct Endpoint {
    Address address;
    uint16_t port = 0;
  };

  struct Outgoing {
    unsigned link = 0;
    bool ipv6 = false;
    // Whom it goes to alone, or none for every machine on the link.
    std::optional<Endpoint> to;
    std::vector<uint8_t> bytes;
  };

  using Send = std::function<void(const Outgoing &)>;
  using Random = std::function<uint32_t()>;

  LocalNames(Send send, Random random);

  void setLinks(std::vector<Link> links, Time now);

  // The name to answer for, without ".local", or empty to answer for none.
  void setHostName(const std::string &name, Time now);

  // The name in use, which is the one set with a number after it when another machine has that
  // one, or empty while there is none.
  const std::string &hostName() const { return label_; }

  // Announces a service of this machine, of a type such as "_ssh._tcp", under the machine's name.
  // Returns what withdraw() takes.
  uint64_t announce(const std::string &type, uint16_t port, Time now);
  void withdraw(uint64_t announced, Time now);

  // Finds the addresses of a name ending in "local". `found` is called once, perhaps before this
  // returns: with whether a machine answered for the name, and its addresses of the families asked
  // for. IPv6 link-local ones, which mean nothing without the link, are left out.
  using Found = std::function<void(bool exists, const std::vector<Address> &addresses)>;
  void find(const std::string &name, bool ipv4, bool ipv6, Time now, Found found);

  // Looks for services of a type while there is a watcher, and for a while after the last one.
  void watch(const std::string &type, Time now);
  void unwatch(const std::string &type, Time now);

  struct Service {
    // What its machine calls it, for a person to read.
    std::string name;
    // The machine's name, ending in ".local".
    std::string host;
    uint16_t port = 0;

    bool operator==(const Service &) const = default;
  };

  // The services of a watched type found so far, by name.
  std::vector<Service> services(const std::string &type) const;

  // Advances with every change to what services() or hostName() says.
  uint64_t generation() const { return generation_; }

  // A message that arrived on a link, from a machine on it.
  void received(unsigned link, const Endpoint &from, std::span<const uint8_t> bytes, Time now);

  // Does what is due, and returns when to be called again, which any other call may bring forward.
  Time run(Time now);

private:
  enum class State {
    // There is no name to answer for, or no link to answer on.
    kSilent,
    // Asking whether another machine has the name.
    kProbing,
    // Telling the links the name is this machine's.
    kAnnouncing,
    kAnnounced,
  };

  struct Announced {
    uint64_t number = 0;
    std::string type;
    uint16_t port = 0;
  };

  // Answers waiting to go to every machine on a link.
  struct Batch {
    unsigned link = 0;
    bool ipv6 = false;
    // To a machine that is probing, which has to be told at once.
    bool defending = false;
    Time due = 0;
    std::vector<dns::Record> answers;
    std::vector<dns::Record> additionals;
  };

  // What is known of another machine's name.
  struct Host {
    struct Held {
      Address address;
      Time received = 0;
      Time expires = 0;
    };
    std::vector<Held> addresses;
    // Until when it is known to have no address of a family.
    Time withoutIpv4 = 0;
    Time withoutIpv6 = 0;

    // Whether anything the machine said of itself still holds.
    bool known(Time now) const;
  };

  struct Waiter {
    bool ipv4 = false;
    bool ipv6 = false;
    Time until = 0;
    Found found;
  };

  // A name being asked about.
  struct Finding {
    dns::Name name;
    // The families asked about, how many times, and when next.
    bool ipv4 = false;
    bool ipv6 = false;
    unsigned asked = 0;
    Time next = 0;
    // When the first of its addresses came, or kNever.
    Time first = kNever;
    std::vector<Waiter> waiters;
  };

  struct Instance {
    dns::Name name;
    uint32_t ttl = 0;
    Time expires = 0;
    // Where it is, once a record says.
    bool located = false;
    std::string host;
    uint16_t port = 0;
    unsigned asked = 0;
    Time next = 0;
  };

  struct Browse {
    dns::Name type;
    unsigned watchers = 0;
    Time until = kNever;
    Time next = 0;
    Time interval = 0;
    std::map<std::string, Instance> instances;
  };

  dns::Name host() const { return {label_, "local"}; }
  const Link *linkOf(unsigned index) const;
  bool own(const Address &address) const;

  // Every record this machine answers with on a link.
  std::vector<dns::Record> records(const Link &link) const;

  void probe(Time at);
  void announceAgain(Time now);
  // Takes back what the links were told, so that nobody keeps the name for as long as its TTL.
  void farewell();
  // Another machine answers for the name.
  void conflict(Time now);

  void question(const Link &link, const Endpoint &from, const dns::Message &message, Time now);
  void answer(const dns::Message &message, Time now);
  void learnAddress(const dns::Record &record, Time now);
  void learnAbsence(const dns::Record &record, Time now);
  void learnService(const dns::Record &record, Time now);

  // Sends a message to every machine on a link, or on all of them.
  void multicast(const Link &link, bool ipv6, const dns::Message &message);
  void multicast(const dns::Message &message);

  void runResponder(Time now);
  void runFinding(Time now);
  void runBrowsing(Time now);

  Send send_;
  Random random_;
  std::vector<Link> links_;
  uint64_t generation_ = 1;

  // The name set, the one in use, and the number after it.
  std::string wanted_;
  std::string label_;
  unsigned suffix_ = 1;
  State state_ = State::kSilent;
  unsigned step_ = 0;
  Time next_ = kNever;
  std::deque<Time> conflicts_;

  std::vector<Announced> announced_;
  uint64_t numbers_ = 0;
  std::vector<Batch> batches_;
  // When each record was last sent to a link, by both.
  std::map<std::string, Time> sent_;

  std::map<std::string, Host> hosts_;
  std::map<std::string, Finding> finding_;
  std::map<std::string, Browse> browses_;
};
} // namespace desktop::network
