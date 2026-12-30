/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Names on the local network
 *   Desktop Network Service
 **********************************************************/
#include "localnames.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <random>

// Names on the local network, on the build machine: DNS messages read and written, and several
// machines on a link whose clock only this moves. See services/network.md#local-names.
namespace {
using namespace desktop::network;
using Time = LocalNames::Time;

constexpr Time kMillisecond = 1000;
constexpr Time kSecond = 1000 * kMillisecond;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

Address ipv4(uint8_t last) {
  Address address;
  address.bytes = {192, 0, 2, last};
  return address;
}

Address ipv6(uint8_t last, bool linkLocal = false) {
  Address address;
  address.ipv6 = true;
  address.bytes = {0x20, 0x01, 0x0d, 0xb8};
  if (linkLocal) {
    address.bytes = {0xfe, 0x80};
  }
  address.bytes[15] = last;
  return address;
}

struct Machine;

// A link every machine is on, which delivers what each sends at once and in order.
struct Net {
  struct Packet {
    Machine *from;
    LocalNames::Outgoing sent;
  };

  Time now = kSecond;
  std::vector<std::unique_ptr<Machine>> machines;
  std::deque<Packet> packets;
  std::mt19937 random{7};
  size_t sent = 0;
  bool spun = false;

  Machine &add(const std::string &name, std::vector<Address> addresses);
  void deliver();
  void pass(Time howLong);
};

struct Machine {
  Net &net;
  std::vector<Address> addresses;
  LocalNames names;
  bool here = true;
  // What came to it alone, at a port of its own.
  std::vector<dns::Message> replies;

  Machine(Net &net, std::vector<Address> addresses)
      : net(net), addresses(std::move(addresses)),
        names(
            [this](const LocalNames::Outgoing &sent) {
              ++this->net.sent;
              this->net.packets.push_back({this, sent});
            },
            [this] { return static_cast<uint32_t>(this->net.random()); }) {}

  Address source(bool six) const {
    for (const auto &address : addresses) {
      if (address.ipv6 == six) {
        return address;
      }
    }
    return {};
  }
};

Machine &Net::add(const std::string &name, std::vector<Address> addresses) {
  machines.push_back(std::make_unique<Machine>(*this, std::move(addresses)));
  auto &machine = *machines.back();
  machine.names.setLinks({{1, machine.addresses}}, now);
  machine.names.setHostName(name, now);
  return machine;
}

void Net::deliver() {
  while (!packets.empty()) {
    auto packet = std::move(packets.front());
    packets.pop_front();
    for (auto &machine : machines) {
      if (!machine->here || !packet.from->here) {
        continue;
      }
      if (packet.sent.to) {
        if (std::find(machine->addresses.begin(), machine->addresses.end(),
                      packet.sent.to->address) == machine->addresses.end()) {
          continue;
        }
        if (packet.sent.to->port != LocalNames::kPort) {
          dns::Message reply;
          check(dns::read(packet.sent.bytes, reply), "a reply reads");
          machine->replies.push_back(std::move(reply));
          continue;
        }
      }
      machine->names.received(1, {packet.from->source(packet.sent.ipv6), LocalNames::kPort},
                              packet.sent.bytes, now);
    }
  }
}

void Net::pass(Time howLong) {
  auto end = now + howLong;
  for (;;) {
    auto next = end;
    for (auto &machine : machines) {
      auto due = machine->names.run(now);
      spun = spun || (due <= now);
      next = std::min(next, std::max(due, now + 1));
    }
    if (!packets.empty()) {
      deliver();
      continue;
    }
    if (now >= end) {
      return;
    }
    now = next;
  }
}

struct Found {
  bool done = false;
  bool exists = false;
  std::vector<Address> addresses;
  Time took = 0;

  bool holds(const Address &address) const {
    return std::find(addresses.begin(), addresses.end(), address) != addresses.end();
  }
};

Found find(Net &net, Machine &machine, const std::string &name, bool four = true, bool six = true) {
  Found found;
  auto started = net.now;
  machine.names.find(name, four, six, net.now, [&](bool exists, const auto &addresses) {
    found = {true, exists, addresses, net.now - started};
  });
  for (int tries = 0; !found.done && (tries < 500); ++tries) {
    net.pass(10 * kMillisecond);
  }
  return found;
}

void messages() {
  dns::Message message;
  message.identifier = 77;
  message.flags = dns::kFlagResponse;
  message.questions.push_back({{"Living Room 1.5", "_smb", "_tcp", "local"}, dns::kTypeSrv});
  dns::Record where;
  where.owner = message.questions[0].name;
  where.type = dns::kTypeSrv;
  where.ttl = 120;
  where.flush = true;
  where.port = 445;
  where.target = {"nas", "local"};
  dns::Record none;
  none.owner = none.target = {"nas", "local"};
  none.type = dns::kTypeNsec;
  none.types = {dns::kTypeA, dns::kTypeSrv};
  dns::Record six;
  six.owner = none.owner;
  six.type = dns::kTypeAaaa;
  six.address = ipv6(9);
  message.answers = {where, none, six};

  dns::Message again;
  check(dns::read(dns::write(message), again), "a message written reads");
  check((again.identifier == 77) && again.response() && (again.questions.size() == 1) &&
            (again.questions[0].name == message.questions[0].name),
        "its question is the one written, dots in a label included");
  check((again.answers.size() == 3) && again.answers[0].says(where) && again.answers[0].flush &&
            (again.answers[0].ttl == 120) && again.answers[1].says(none) &&
            again.answers[2].says(six),
        "and so are its records");

  // A name that points back to one before it, and one that points to itself.
  const std::vector<uint8_t> compressed = {
      0,   0,   0x84, 0, 0,  0, 0, 1, 0, 0, 0,  0, 3, 'N', 'a', 's', 5,   'l',  'o', 'c',
      'a', 'l', 0,    0, 12, 0, 1, 0, 0, 0, 10, 0, 6, 3,   'a', 'b', 'c', 0xc0, 16};
  check(dns::read(compressed, again) && (dns::text(again.answers[0].owner) == "nas.local") &&
            (dns::text(again.answers[0].target) == "abc.local"),
        "a compressed name reads");
  auto looping = compressed;
  looping.back() = 34;
  check(!dns::read(looping, again), "one that points at itself does not");

  check(dns::text(dns::reverseOf(ipv4(9))) == "9.2.0.192.in-addr.arpa", "an IPv4 reverse name");
  check(dns::text(dns::reverseOf(ipv6(0x12))).starts_with("2.1.0.0.") &&
            dns::text(dns::reverseOf(ipv6(0x12))).ends_with(".8.b.d.0.1.0.0.2.ip6.arpa"),
        "an IPv6 reverse name");

  // Cut short anywhere, or with bytes changed, a message reads or does not, and nothing worse.
  std::mt19937 random(3);
  for (const auto &whole : {dns::write(message), compressed}) {
    for (int round = 0; round < 20000; ++round) {
      auto bytes = whole;
      for (unsigned change = random() % 4; change; --change) {
        bytes[random() % bytes.size()] = static_cast<uint8_t>(random());
      }
      bytes.resize(random() % (bytes.size() + 1));
      (void)dns::read(bytes, again);
    }
  }
}

void hosts() {
  Net net;
  auto &one = net.add("one", {ipv4(1), ipv6(1, true), ipv6(1)});
  auto &two = net.add("two", {ipv4(2)});
  auto early = find(net, two, "one.local");
  check(!early.exists || (early.took >= 500 * kMillisecond),
        "a name is not answered for before it is claimed");
  net.pass(3 * kSecond);
  check((one.names.hostName() == "one") && (two.names.hostName() == "two"),
        "names nobody else has are kept");

  auto found = find(net, two, "ONE.local");
  check(found.exists && found.holds(ipv4(1)) && found.holds(ipv6(1)) &&
            (found.addresses.size() == 2),
        "a name is found, with its addresses that need no link");
  check(found.took <= 100 * kMillisecond, "soon");
  auto sent = net.sent;
  check(find(net, two, "one.local").holds(ipv4(1)) && (net.sent == sent),
        "and again without asking");
  net.pass(121 * kSecond);
  sent = net.sent;
  check(find(net, two, "one.local").holds(ipv4(1)) && (net.sent > sent),
        "until its records run out");

  found = find(net, one, "two.local", false, true);
  check(found.exists && found.addresses.empty() && (found.took <= 100 * kMillisecond),
        "a machine says it has no address of a family");
  found = find(net, one, "three.local");
  check(!found.exists && (found.took >= 2 * kSecond) && (found.took <= 4 * kSecond),
        "a name nobody has is given up on");

  // Every address changes, as when a lease does.
  one.addresses = {ipv4(11)};
  one.names.setLinks({{1, one.addresses}}, net.now);
  net.pass(2 * kSecond);
  found = find(net, two, "one.local");
  check(found.addresses == std::vector{ipv4(11)}, "a new address replaces the old");

  one.names.setHostName("other", net.now);
  net.pass(3 * kSecond);
  check(!find(net, two, "one.local").exists && find(net, two, "other.local").holds(ipv4(11)),
        "a name let go is forgotten");
  check(!net.spun, "nothing is due in the past");
}

void conflicts() {
  // Two machines that start together, as after a power cut, and a third that comes later.
  Net net;
  auto &one = net.add("desktop", {ipv4(1)});
  auto &two = net.add("desktop", {ipv4(2)});
  net.pass(10 * kSecond);
  auto first = one.names.hostName();
  auto second = two.names.hostName();
  check(((first == "desktop") && (second == "desktop-2")) ||
            ((first == "desktop-2") && (second == "desktop")),
        "one of two machines that start together keeps the name");

  auto &three = net.add("Desktop", {ipv4(3), ipv6(3)});
  net.pass(10 * kSecond);
  check((one.names.hostName() == first) && (two.names.hostName() == second) &&
            (three.names.hostName() == "Desktop-3"),
        "a machine that comes later takes another");
  auto found = find(net, three, "desktop-2.local");
  check(found.addresses.size() == 1 && found.holds((first == "desktop-2") ? ipv4(1) : ipv4(2)),
        "each name is one machine's");

  // Two networks with a machine of the same name each, joined.
  Net apart;
  auto &left = apart.add("desktop", {ipv4(1)});
  apart.pass(5 * kSecond);
  left.here = false;
  auto &right = apart.add("desktop", {ipv4(2)});
  apart.pass(5 * kSecond);
  left.here = true;
  check(left.names.hostName() == right.names.hostName(), "machines apart may share a name");
  right.names.setLinks({{1, {ipv4(2), ipv6(2)}}}, apart.now);
  apart.pass(20 * kSecond);
  check(left.names.hostName() != right.names.hostName(), "until they are on one link");

  // A machine on one network by a cable and by radio hears itself, which is no conflict.
  Net twice;
  auto &both = twice.add("both", {ipv4(1)});
  twice.pass(3 * kSecond);
  both.names.setLinks({{1, {ipv4(1)}}, {2, {ipv4(4)}}}, twice.now);
  both.addresses = {ipv4(1), ipv4(4)};
  twice.pass(5 * kSecond);
  check(both.names.hostName() == "both", "a machine does not conflict with itself");
  check(!net.spun && !apart.spun && !twice.spun, "nothing is due in the past");
}

void services() {
  Net net;
  auto &nas = net.add("nas", {ipv4(5)});
  auto &desk = net.add("desk", {ipv4(6)});
  auto announced = nas.names.announce("_smb._tcp", 445, net.now);
  nas.names.announce("_ssh._tcp", 22, net.now);
  net.pass(5 * kSecond);

  auto before = desk.names.generation();
  desk.names.watch("_smb._tcp", net.now);
  net.pass(kSecond);
  using Services = std::vector<LocalNames::Service>;
  check(desk.names.services("_smb._tcp") == Services{{"nas", "nas.local", 445}},
        "a service is found, and only of its type");
  check(desk.names.generation() != before, "and told of");
  check(find(net, desk, "nas.local").holds(ipv4(5)), "its machine is found by the name it gives");

  // What is known is said with each question, so nobody answers it again.
  net.pass(10 * kSecond);
  auto sent = net.sent;
  net.pass(200 * kSecond);
  check(net.sent - sent <= 5, "a service known is not told of again");

  nas.names.withdraw(announced, net.now);
  net.pass(100 * kMillisecond);
  check(desk.names.services("_smb._tcp").empty(), "one withdrawn goes");

  nas.names.announce("_smb._tcp", 1445, net.now);
  net.pass(5 * kSecond);
  check(desk.names.services("_smb._tcp") == Services{{"nas", "nas.local", 1445}},
        "one that comes later is found without asking");

  nas.here = false;
  net.pass(5000 * kSecond);
  check(desk.names.services("_smb._tcp").empty(), "one whose machine went silent runs out");

  desk.names.unwatch("_smb._tcp", net.now);
  net.pass(20 * kSecond);
  sent = net.sent;
  net.pass(500 * kSecond);
  check(net.sent == sent, "nothing is asked once nobody watches");
  check(!net.spun, "nothing is due in the past");
}

void plain() {
  // A resolver that knows only plain DNS, asking the group from a port of its own.
  Net net;
  auto &one = net.add("one", {ipv4(1)});
  auto &asker = net.add("", {ipv4(9)});
  net.pass(3 * kSecond);
  dns::Message question;
  question.identifier = 1234;
  question.questions.push_back({{"one", "local"}, dns::kTypeA});
  one.names.received(1, {ipv4(9), 40000}, dns::write(question), net.now);
  net.pass(10 * kMillisecond);
  check((asker.replies.size() == 1) && (asker.replies[0].identifier == 1234) &&
            (asker.replies[0].questions.size() == 1) && (asker.replies[0].answers.size() == 1) &&
            (asker.replies[0].answers[0].address == ipv4(1)) &&
            (asker.replies[0].answers[0].ttl <= 10) && !asker.replies[0].answers[0].flush,
        "it is answered as a server would answer");
  check(asker.names.hostName().empty() && !find(net, one, "asker.local").exists,
        "a machine with no name answers for none");

  // Whatever is sent, a machine keeps answering and never has to run at once.
  std::mt19937 random(5);
  std::vector<std::vector<uint8_t>> seeds;
  question.questions.push_back({{"_services", "_dns-sd", "_udp", "local"}, dns::kTypePtr});
  seeds.push_back(dns::write(question));
  dns::Record record;
  record.owner = {"_smb", "_tcp", "local"};
  record.type = dns::kTypePtr;
  record.ttl = 4500;
  record.target = {"x", "_smb", "_tcp", "local"};
  dns::Message response;
  response.flags = dns::kFlagResponse;
  response.answers.push_back(record);
  seeds.push_back(dns::write(response));
  one.names.watch("_smb._tcp", net.now);
  for (int round = 0; round < 20000; ++round) {
    auto bytes = seeds[random() % seeds.size()];
    for (unsigned change = random() % 5; change; --change) {
      bytes[random() % bytes.size()] = static_cast<uint8_t>(random());
    }
    one.names.received(1, {ipv4(9), LocalNames::kPort}, bytes, net.now);
    if (!(round % 16)) {
      net.pass(5 * kMillisecond);
    }
  }
  net.pass(10 * kSecond);
  check(one.names.services("_smb._tcp").size() <= 128, "what others can make it hold is bounded");
  one.names.setHostName("last", net.now);
  net.pass(5 * kSecond);
  check(find(net, asker, "last.local").holds(ipv4(1)), "and it still answers");
  check(!net.spun, "nothing is due in the past");
}
} // namespace

int main() {
  messages();
  hosts();
  conflicts();
  services();
  plain();
  return failures ? 1 : 0;
}
