/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Names on the local network
 *   Desktop Network Service
 **********************************************************/
#include "localnames.h"

#include "domains.h"

#include <algorithm>
#include <utility>

namespace desktop::network {
namespace {
using dns::Message;
using dns::Name;
using dns::Question;
using dns::Record;

constexpr LocalNames::Time kMillisecond = 1000;
constexpr LocalNames::Time kSecond = 1000 * kMillisecond;

// The TTLs RFC 6762 recommends (10): for a record that names a host or an address, and for others.
constexpr uint32_t kHostSeconds = 120;
constexpr uint32_t kOtherSeconds = 4500;

// The longest a resolver that does not know multicast DNS may keep an answer (6.7).
constexpr uint32_t kLegacySeconds = 10;

// How a name is claimed (8.1 and 8.3).
constexpr unsigned kProbes = 3;
constexpr LocalNames::Time kProbeInterval = 250 * kMillisecond;
constexpr unsigned kAnnouncements = 2;
constexpr LocalNames::Time kAnnounceInterval = kSecond;

// How long a machine that loses to another probing for the same name waits to try again (8.2).
constexpr LocalNames::Time kLost = kSecond;

// Once this many conflicts come within a while, names are tried more slowly (8.1).
constexpr size_t kConflicts = 15;
constexpr LocalNames::Time kConflictsWithin = 10 * kSecond;
constexpr LocalNames::Time kConflictWait = 5 * kSecond;

// A record is not sent to a link again sooner than this, except to defend it (6).
constexpr LocalNames::Time kSendInterval = kSecond;

// When a name is asked about again, when it is given up on, and how long after its first address
// the others are waited for.
constexpr unsigned kQuestions = 2;
constexpr LocalNames::Time kQuestionInterval = kSecond;
constexpr LocalNames::Time kQuestionTimeout = 3 * kSecond;
constexpr LocalNames::Time kQuestionSettles = 100 * kMillisecond;

// Services are asked about at intervals that grow from the first to the last, and no longer once
// nobody has watched for a while.
constexpr LocalNames::Time kBrowseFirst = kSecond;
constexpr LocalNames::Time kBrowseLast = 60 * kSecond;
constexpr LocalNames::Time kBrowseKept = 10 * kSecond;
constexpr unsigned kLocates = 3;

// The known answers a question carries take no more than this, so that it fits in a packet.
constexpr size_t kMostKnown = 1000;

// What a link's other machines can make this one hold.
constexpr size_t kMostHosts = 256;
constexpr size_t kMostInstances = 128;
constexpr uint32_t kMostSeconds = 4500;

constexpr size_t kMaxLabel = 63;

const Name kServiceTypes = {"_services", "_dns-sd", "_udp", "local"};

bool linkLocal(const Address &address) {
  return address.ipv6 && (address.bytes[0] == 0xfe) && ((address.bytes[1] & 0xc0) == 0x80);
}

// A type such as "_smb._tcp" as the name its services are listed under.
Name listOf(const std::string &type) {
  auto name = dns::nameOf(type);
  name.emplace_back("local");
  return name;
}

Name instanceOf(const std::string &label, const std::string &type) {
  auto name = listOf(type);
  name.insert(name.begin(), label);
  return name;
}

Record recordOf(Name owner, uint16_t type, uint32_t ttl, bool flush) {
  Record record;
  record.owner = std::move(owner);
  record.type = type;
  record.ttl = ttl;
  record.flush = flush;
  return record;
}

void add(std::vector<Record> &into, const Record &record) {
  if (std::none_of(into.begin(), into.end(),
                   [&](const auto &known) { return known.says(record); })) {
    into.push_back(record);
  }
}

// Whether a person can read a name: UTF-8 without control characters.
bool readable(const std::string &text) {
  size_t following = 0;
  for (auto character : text) {
    auto byte = static_cast<unsigned char>(character);
    if (following) {
      if ((byte & 0xc0) != 0x80) {
        return false;
      }
      --following;
    } else if (byte < 0x80) {
      if ((byte < 0x20) || (byte == 0x7f)) {
        return false;
      }
    } else if ((byte >= 0xc2) && (byte < 0xf5)) {
      following = (byte < 0xe0) ? 1 : (byte < 0xf0) ? 2 : 3;
    } else {
      return false;
    }
  }
  return !text.empty() && !following;
}

LocalNames::Time after(LocalNames::Time now, uint32_t seconds) {
  return now + std::min(seconds, kMostSeconds) * kSecond;
}
} // namespace

LocalNames::LocalNames(Send send, Random random)
    : send_(std::move(send)), random_(std::move(random)) {}

bool LocalNames::Link::has(bool ipv6) const {
  return std::any_of(addresses.begin(), addresses.end(),
                     [&](const auto &address) { return address.ipv6 == ipv6; });
}

bool LocalNames::Host::known(Time now) const {
  return (withoutIpv4 > now) || (withoutIpv6 > now) ||
         std::any_of(addresses.begin(), addresses.end(),
                     [&](const auto &held) { return held.expires > now; });
}

const LocalNames::Link *LocalNames::linkOf(unsigned index) const {
  auto found = std::find_if(links_.begin(), links_.end(),
                            [&](const auto &link) { return link.index == index; });
  return (found == links_.end()) ? nullptr : &*found;
}

bool LocalNames::own(const Address &address) const {
  return std::any_of(links_.begin(), links_.end(), [&](const auto &link) {
    return std::find(link.addresses.begin(), link.addresses.end(), address) != link.addresses.end();
  });
}

void LocalNames::setLinks(std::vector<Link> links, Time now) {
  std::erase_if(links, [](const auto &link) { return link.addresses.empty(); });
  if (links == links_) {
    return;
  }

  auto held = [](const std::vector<Link> &all, const Link &one) {
    return std::any_of(all.begin(), all.end(),
                       [&](const auto &link) { return link.index == one.index; });
  };
  auto old = std::exchange(links_, std::move(links));
  auto joined =
      std::any_of(links_.begin(), links_.end(), [&](const auto &link) { return !held(old, link); });
  auto left =
      std::any_of(old.begin(), old.end(), [&](const auto &link) { return !held(links_, link); });

  // Another link may have other machines on it with other names, this machine's among them.
  std::erase_if(batches_, [&](const auto &batch) { return !linkOf(batch.link); });
  sent_.clear();
  if (joined || left) {
    hosts_.clear();
    for (auto &[key, browse] : browses_) {
      generation_ += browse.instances.empty() ? 0 : 1;
      browse.instances.clear();
      browse.next = now;
      browse.interval = kBrowseFirst;
    }
    for (auto &[key, finding] : finding_) {
      finding.asked = 0;
      finding.next = now;
    }
  }

  // Addresses gone from a link still there are taken back, which announcing the others does not do
  // for the last of a family.
  for (const auto &link : old) {
    const auto *kept = linkOf(link.index);
    if (!kept || ((state_ != State::kAnnouncing) && (state_ != State::kAnnounced))) {
      continue;
    }
    Message message;
    message.flags = dns::kFlagResponse | dns::kFlagAuthoritative;
    for (const auto &address : link.addresses) {
      if (std::find(kept->addresses.begin(), kept->addresses.end(), address) ==
          kept->addresses.end()) {
        message.answers.push_back(
            recordOf(host(), address.ipv6 ? dns::kTypeAaaa : dns::kTypeA, 0, false));
        message.answers.back().address = address;
      }
    }
    if (!message.answers.empty()) {
      for (auto ipv6 : {false, true}) {
        multicast(*kept, ipv6, message);
      }
    }
  }

  if (label_.empty() || links_.empty()) {
    state_ = State::kSilent;
    next_ = kNever;
  } else if (joined || (state_ == State::kSilent)) {
    probe(now + random_() % kProbeInterval);
  } else if (state_ != State::kProbing) {
    announceAgain(now);
  }
}

void LocalNames::setHostName(const std::string &name, Time now) {
  if (name == wanted_) {
    return;
  }

  farewell();
  wanted_ = name;
  label_ = name.substr(0, kMaxLabel);
  suffix_ = 1;
  ++generation_;
  if (label_.empty() || links_.empty()) {
    state_ = State::kSilent;
    next_ = kNever;
  } else {
    probe(now + random_() % kProbeInterval);
  }
}

uint64_t LocalNames::announce(const std::string &type, uint16_t port, Time now) {
  announced_.push_back({++numbers_, type, port});
  if ((state_ == State::kAnnouncing) || (state_ == State::kAnnounced)) {
    probe(now);
  }
  return numbers_;
}

void LocalNames::withdraw(uint64_t announced, Time) {
  auto found = std::find_if(announced_.begin(), announced_.end(),
                            [&](const auto &each) { return each.number == announced; });
  if (found == announced_.end()) {
    return;
  }

  auto gone = *found;
  announced_.erase(found);
  if ((state_ != State::kAnnouncing) && (state_ != State::kAnnounced)) {
    return;
  }
  Message message;
  message.flags = dns::kFlagResponse | dns::kFlagAuthoritative;
  auto pointer = recordOf(listOf(gone.type), dns::kTypePtr, 0, false);
  pointer.target = instanceOf(label_, gone.type);
  message.answers.push_back(std::move(pointer));
  multicast(message);
}

std::vector<Record> LocalNames::records(const Link &link) const {
  std::vector<Record> all;
  if (label_.empty()) {
    return all;
  }

  for (const auto &address : link.addresses) {
    auto record = recordOf(host(), address.ipv6 ? dns::kTypeAaaa : dns::kTypeA, kHostSeconds, true);
    record.address = address;
    all.push_back(std::move(record));

    auto reverse = recordOf(dns::reverseOf(address), dns::kTypePtr, kHostSeconds, true);
    reverse.target = host();
    all.push_back(std::move(reverse));
  }

  for (const auto &service : announced_) {
    auto instance = instanceOf(label_, service.type);
    auto where = recordOf(instance, dns::kTypeSrv, kHostSeconds, true);
    where.port = service.port;
    where.target = host();
    all.push_back(std::move(where));

    // Nothing more to say of it, which is one empty string.
    auto more = recordOf(instance, dns::kTypeTxt, kOtherSeconds, true);
    more.data = {0};
    all.push_back(std::move(more));

    auto listed = recordOf(listOf(service.type), dns::kTypePtr, kOtherSeconds, false);
    listed.target = instance;
    all.push_back(std::move(listed));

    auto type = recordOf(kServiceTypes, dns::kTypePtr, kOtherSeconds, false);
    type.target = listOf(service.type);
    add(all, type);
  }
  return all;
}

void LocalNames::probe(Time at) {
  state_ = State::kProbing;
  step_ = 0;
  next_ = at;
  batches_.clear();
  sent_.clear();
}

void LocalNames::announceAgain(Time now) {
  state_ = State::kAnnouncing;
  step_ = 0;
  next_ = now;
}

void LocalNames::farewell() {
  if ((state_ != State::kAnnouncing) && (state_ != State::kAnnounced)) {
    return;
  }
  for (const auto &link : links_) {
    Message message;
    message.flags = dns::kFlagResponse | dns::kFlagAuthoritative;
    message.answers = records(link);
    for (auto &record : message.answers) {
      record.ttl = 0;
    }
    for (auto ipv6 : {false, true}) {
      multicast(link, ipv6, message);
    }
  }
}

void LocalNames::conflict(Time now) {
  while (!conflicts_.empty() && (now - conflicts_.front() > kConflictsWithin)) {
    conflicts_.pop_front();
  }
  conflicts_.push_back(now);
  if (conflicts_.size() > kConflicts) {
    conflicts_.pop_front();
  }

  // A name in use is probed for again, which the other machine answers if it means to keep it, and
  // one being probed for is given up for the next.
  if (state_ == State::kProbing) {
    auto number = "-" + std::to_string(++suffix_);
    label_ = wanted_.substr(0, kMaxLabel - number.size()) + number;
    ++generation_;
  }
  probe((conflicts_.size() >= kConflicts) ? now + kConflictWait : now);
}

void LocalNames::multicast(const Link &link, bool ipv6, const Message &message) {
  if (link.has(ipv6)) {
    send_({link.index, ipv6, std::nullopt, dns::write(message)});
  }
}

void LocalNames::multicast(const Message &message) {
  for (const auto &link : links_) {
    for (auto ipv6 : {false, true}) {
      multicast(link, ipv6, message);
    }
  }
}

void LocalNames::received(unsigned index, const Endpoint &from, std::span<const uint8_t> bytes,
                          Time now) {
  // What this machine sent on one link may come in on another that reaches the same machines.
  const auto *link = linkOf(index);
  if (!link || own(from.address)) {
    return;
  }

  Message message;
  if (!dns::read(bytes, message) || (message.flags & dns::kFlagsOpcode) || message.code()) {
    return;
  }
  if (!message.response()) {
    question(*link, from, message, now);
  } else if (from.port == kPort) {
    answer(message, now);
  }
}

void LocalNames::question(const Link &link, const Endpoint &from, const Message &message,
                          Time now) {
  auto all = records(link);
  auto probed = !message.authorities.empty();

  if (state_ == State::kProbing) {
    // Another machine is probing for the same name at the same time. The one whose records come
    // later in order has it (RFC 6762, 8.2).
    using Ordered = std::vector<std::pair<uint16_t, std::vector<uint8_t>>>;
    auto ordered = [](const std::vector<Record> &records, const Name &name) {
      Ordered data;
      for (const auto &record : records) {
        if (dns::same(record.owner, name)) {
          data.emplace_back(record.type, dns::dataOf(record));
        }
      }
      std::sort(data.begin(), data.end());
      return data;
    };
    for (const auto &asked : message.questions) {
      // One from another port is not a machine's claim.
      if (from.port != kPort) {
        break;
      }
      auto mine = ordered(all, asked.name);
      auto theirs = ordered(message.authorities, asked.name);
      if (!mine.empty() && !theirs.empty() && (mine < theirs)) {
        probe(now + kLost);
        return;
      }
    }
    return;
  }
  if (state_ == State::kSilent) {
    return;
  }

  Message reply;
  reply.flags = dns::kFlagResponse | dns::kFlagAuthoritative;
  auto alone = true;
  auto shared = false;
  auto give = [&](const Record &record) {
    auto known = std::any_of(message.answers.begin(), message.answers.end(), [&](auto &each) {
      return each.says(record) && (each.ttl >= record.ttl / 2);
    });
    if (!known) {
      add(reply.answers, record);
      shared = shared || !record.flush;
    }
  };
  for (const auto &asked : message.questions) {
    if ((asked.recordClass != dns::kClassInternet) && (asked.recordClass != dns::kClassAny)) {
      continue;
    }
    alone = alone && asked.unicast;
    auto none = recordOf({}, dns::kTypeNsec, kHostSeconds, true);
    auto answered = false;
    for (const auto &record : all) {
      if (!dns::same(record.owner, asked.name)) {
        continue;
      }
      if (record.flush) {
        none.owner = record.owner;
        none.target = record.owner;
        none.types.push_back(record.type);
      }
      if ((asked.type == record.type) || (asked.type == dns::kTypeAny)) {
        answered = true;
        give(record);
      }
    }

    // This machine's name, but no record of the type, which is said rather than left to a timeout.
    if (!answered && !none.types.empty()) {
      std::sort(none.types.begin(), none.types.end());
      none.types.erase(std::unique(none.types.begin(), none.types.end()), none.types.end());
      give(none);
    }
  }
  if (reply.answers.empty()) {
    return;
  }

  // What whoever asked will ask next: where a service is, and the addresses there.
  auto locates = false;
  for (const auto &record : reply.answers) {
    locates = locates || (record.type == dns::kTypeSrv) || !record.flush;
    if (record.type != dns::kTypePtr) {
      continue;
    }
    for (const auto &more : all) {
      if (((more.type == dns::kTypeSrv) || (more.type == dns::kTypeTxt)) &&
          dns::same(more.owner, record.target)) {
        add(reply.additionals, more);
      }
    }
  }
  for (const auto &more : all) {
    if (locates && ((more.type == dns::kTypeA) || (more.type == dns::kTypeAaaa))) {
      add(reply.additionals, more);
    }
  }
  std::erase_if(reply.additionals, [&](const auto &more) {
    return std::any_of(reply.answers.begin(), reply.answers.end(),
                       [&](const auto &given) { return given.says(more); });
  });

  // A resolver that knows only plain DNS is answered as a server would.
  if (from.port != kPort) {
    reply.identifier = message.identifier;
    reply.questions = message.questions;
    for (auto &asked : reply.questions) {
      asked.unicast = false;
    }
    for (auto *records : {&reply.answers, &reply.additionals}) {
      for (auto &record : *records) {
        record.ttl = std::min(record.ttl, kLegacySeconds);
        record.flush = false;
      }
    }
  }
  if (alone || (from.port != kPort)) {
    send_({link.index, from.address.ipv6, from, dns::write(reply)});
    return;
  }

  // Several machines may answer for a name they share, so each waits a little.
  auto due = shared ? now + (20 + random_() % 100) * kMillisecond : now;
  auto batch = std::find_if(batches_.begin(), batches_.end(), [&](const auto &waiting) {
    return (waiting.link == link.index) && (waiting.ipv6 == from.address.ipv6);
  });
  if (batch == batches_.end()) {
    batch = batches_.insert(batches_.end(), {link.index, from.address.ipv6, probed, due, {}, {}});
  }
  batch->defending = batch->defending || probed;
  batch->due = std::min(batch->due, due);
  for (const auto &record : reply.answers) {
    add(batch->answers, record);
  }
  for (const auto &record : reply.additionals) {
    add(batch->additionals, record);
  }
}

void LocalNames::answer(const Message &message, Time now) {
  // Whether another machine says something else of what is this one's.
  if (state_ != State::kSilent) {
    auto disputed = [&](const Record &record) {
      if (!record.ttl) {
        return false;
      }
      if ((record.type == dns::kTypeA) || (record.type == dns::kTypeAaaa)) {
        return dns::same(record.owner, host()) && !own(record.address);
      }
      return (record.type == dns::kTypeSrv) &&
             std::any_of(announced_.begin(), announced_.end(), [&](const auto &service) {
               return dns::same(record.owner, instanceOf(label_, service.type)) &&
                      !dns::same(record.target, host());
             });
    };
    if (std::any_of(message.answers.begin(), message.answers.end(), disputed) ||
        std::any_of(message.additionals.begin(), message.additionals.end(), disputed)) {
      conflict(now);
    }
  }

  // The services a list names before where they are, which only those it named are asked for.
  for (auto lists : {true, false}) {
    for (const auto *records : {&message.answers, &message.additionals}) {
      for (const auto &record : *records) {
        if ((record.recordClass != dns::kClassInternet) ||
            (lists != (record.type == dns::kTypePtr))) {
          continue;
        }
        switch (record.type) {
        case dns::kTypePtr:
        case dns::kTypeSrv:
          learnService(record, now);
          break;
        case dns::kTypeA:
        case dns::kTypeAaaa:
          learnAddress(record, now);
          break;
        case dns::kTypeNsec:
          learnAbsence(record, now);
          break;
        default:
          break;
        }
      }
    }
  }
}

void LocalNames::learnAddress(const Record &record, Time now) {
  // Only of names somebody has asked about, or that a service found is at.
  auto key = dns::text(record.owner);
  auto finding = finding_.find(key);
  auto wanted =
      (finding != finding_.end()) || hosts_.contains(key) ||
      std::any_of(browses_.begin(), browses_.end(), [&](const auto &browse) {
        return std::any_of(browse.second.instances.begin(), browse.second.instances.end(),
                           [&](const auto &instance) { return instance.second.host == key; });
      });
  if (!wanted || (!hosts_.contains(key) && (hosts_.size() >= kMostHosts))) {
    return;
  }

  auto &host = hosts_[key];
  std::erase_if(host.addresses, [&](const auto &held) {
    return (held.address == record.address) ||
           (record.flush && (held.address.ipv6 == record.address.ipv6) &&
            (now - held.received > kSecond));
  });
  if (!record.ttl) {
    // Perhaps the name with it, so what its machine said it does not have is asked again.
    host.withoutIpv4 = host.withoutIpv6 = 0;
    return;
  }
  if (linkLocal(record.address)) {
    return;
  }
  host.addresses.push_back({record.address, now, after(now, record.ttl)});
  (record.address.ipv6 ? host.withoutIpv6 : host.withoutIpv4) = 0;
  if (finding != finding_.end()) {
    finding->second.first = std::min(finding->second.first, now);
  }
}

void LocalNames::learnAbsence(const Record &record, Time now) {
  auto key = dns::text(record.owner);
  if (!finding_.contains(key) && !hosts_.contains(key)) {
    return;
  }
  auto has = [&](uint16_t type) {
    return std::find(record.types.begin(), record.types.end(), type) != record.types.end();
  };
  if (!hosts_.contains(key) && (hosts_.size() >= kMostHosts)) {
    return;
  }
  auto &host = hosts_[key];
  host.withoutIpv4 = has(dns::kTypeA) ? 0 : after(now, record.ttl);
  host.withoutIpv6 = has(dns::kTypeAaaa) ? 0 : after(now, record.ttl);
}

void LocalNames::learnService(const Record &record, Time now) {
  for (auto &[key, browse] : browses_) {
    if (record.type == dns::kTypePtr) {
      // "<name>.<type>.local", listed under "<type>.local".
      if (!dns::same(record.owner, browse.type) ||
          (record.target.size() != browse.type.size() + 1) ||
          !dns::same({record.target.begin() + 1, record.target.end()}, browse.type) ||
          !readable(record.target.front())) {
        continue;
      }
      auto named = dns::text(record.target);
      auto known = browse.instances.find(named);
      if (!record.ttl) {
        if (known != browse.instances.end()) {
          generation_ += known->second.located ? 1 : 0;
          browse.instances.erase(known);
        }
        continue;
      }
      if (known == browse.instances.end()) {
        if (browse.instances.size() >= kMostInstances) {
          continue;
        }
        known = browse.instances.emplace(named, Instance{}).first;
        known->second.name = record.target;
        known->second.next = now;
      }
      known->second.ttl = std::min(record.ttl, kMostSeconds);
      known->second.expires = after(now, record.ttl);
      continue;
    }

    auto known = browse.instances.find(dns::text(record.owner));
    if (known == browse.instances.end()) {
      continue;
    }
    auto &instance = known->second;
    auto host = dns::text(record.target);
    auto located = record.ttl && record.port && normalizeName(host);
    if ((located != instance.located) ||
        (located && ((host != instance.host) || (record.port != instance.port)))) {
      ++generation_;
    }
    instance.located = located;
    instance.host = located ? host : std::string();
    instance.port = located ? record.port : 0;
    if (!located) {
      instance.asked = 0;
      instance.next = now + kSecond;
    }
  }
}

void LocalNames::find(const std::string &name, bool ipv4, bool ipv6, Time now, Found found) {
  auto key = dns::text(dns::nameOf(name));
  auto &finding = finding_[key];
  finding.name = dns::nameOf(name);
  if ((ipv4 && !finding.ipv4) || (ipv6 && !finding.ipv6) || (finding.asked == kQuestions)) {
    finding.ipv4 = finding.ipv4 || ipv4;
    finding.ipv6 = finding.ipv6 || ipv6;
    finding.asked = 0;
    finding.next = now;
  }
  finding.waiters.push_back({ipv4, ipv6, now + kQuestionTimeout, std::move(found)});

  // What is known already is given at once.
  runFinding(now);
}

void LocalNames::watch(const std::string &type, Time now) {
  auto &browse = browses_[type];
  if (browse.type.empty()) {
    browse.type = listOf(type);
    browse.next = now;
    browse.interval = kBrowseFirst;
  }
  ++browse.watchers;
  browse.until = kNever;
}

void LocalNames::unwatch(const std::string &type, Time now) {
  auto found = browses_.find(type);
  if ((found != browses_.end()) && found->second.watchers && !--found->second.watchers) {
    found->second.until = now + kBrowseKept;
  }
}

std::vector<LocalNames::Service> LocalNames::services(const std::string &type) const {
  std::vector<Service> all;
  if (auto found = browses_.find(type); found != browses_.end()) {
    for (const auto &[key, instance] : found->second.instances) {
      if (instance.located) {
        all.push_back({instance.name.front(), instance.host, instance.port});
      }
    }
  }
  return all;
}

void LocalNames::runResponder(Time now) {
  if (next_ <= now) {
    if ((state_ == State::kProbing) && (step_ < kProbes)) {
      for (const auto &link : links_) {
        Message message;
        for (auto &record : records(link)) {
          // Only what is this machine's alone, which its addresses' own names are however they
          // are asked for.
          if (!record.flush || (record.type == dns::kTypePtr)) {
            continue;
          }
          if (std::none_of(
                  message.questions.begin(), message.questions.end(),
                  [&](const auto &asked) { return dns::same(asked.name, record.owner); })) {
            message.questions.push_back(
                {record.owner, dns::kTypeAny, dns::kClassInternet, step_ == 0});
          }
          record.flush = false;
          message.authorities.push_back(std::move(record));
        }
        for (auto ipv6 : {false, true}) {
          multicast(link, ipv6, message);
        }
      }
      ++step_;
      next_ = now + kProbeInterval;
    } else {
      if (state_ == State::kProbing) {
        state_ = State::kAnnouncing;
        step_ = 0;
      }
      for (const auto &link : links_) {
        Message message;
        message.flags = dns::kFlagResponse | dns::kFlagAuthoritative;
        message.answers = records(link);
        for (auto ipv6 : {false, true}) {
          multicast(link, ipv6, message);
        }
      }
      next_ = (++step_ < kAnnouncements) ? now + kAnnounceInterval : kNever;
      state_ = (step_ < kAnnouncements) ? State::kAnnouncing : State::kAnnounced;
    }
  }

  for (auto at = batches_.begin(); at != batches_.end();) {
    if (at->due > now) {
      ++at;
      continue;
    }
    auto batch = std::move(*at);
    at = batches_.erase(at);
    const auto *link = linkOf(batch.link);
    if (!link) {
      continue;
    }

    Message message;
    message.flags = dns::kFlagResponse | dns::kFlagAuthoritative;
    for (auto &record : batch.answers) {
      auto data = dns::dataOf(record);
      auto key = std::to_string(batch.link) + (batch.ipv6 ? " 6 " : " 4 ") +
                 std::to_string(record.type) + " " + dns::text(record.owner) + " " +
                 std::string(data.begin(), data.end());
      auto [last, first] = sent_.try_emplace(std::move(key), now);
      if (!first && !batch.defending && (now - last->second < kSendInterval)) {
        continue;
      }
      last->second = now;
      message.answers.push_back(std::move(record));
    }
    if (!message.answers.empty()) {
      message.additionals = std::move(batch.additionals);
      multicast(*link, batch.ipv6, message);
    }
  }
}

void LocalNames::runFinding(Time now) {
  // Called once every name has been seen to, since one may ask for another.
  std::vector<std::function<void()>> done;
  for (auto at = finding_.begin(); at != finding_.end();) {
    auto &[key, finding] = *at;
    auto known = hosts_.find(key);
    if (known != hosts_.end()) {
      std::erase_if(known->second.addresses, [&](const auto &held) { return held.expires <= now; });
    }

    // Whether a family is answered: with an address, or that there is none.
    auto answered = [&](bool ipv6) {
      return (known != hosts_.end()) &&
             (((ipv6 ? known->second.withoutIpv6 : known->second.withoutIpv4) > now) ||
              std::any_of(known->second.addresses.begin(), known->second.addresses.end(),
                          [&](const auto &held) { return held.address.ipv6 == ipv6; }));
    };
    auto settled = (finding.first != kNever) && (now >= finding.first + kQuestionSettles);
    std::erase_if(finding.waiters, [&](auto &waiter) {
      auto all = (!waiter.ipv4 || answered(false)) && (!waiter.ipv6 || answered(true));
      std::vector<Address> addresses;
      if (known != hosts_.end()) {
        for (const auto &held : known->second.addresses) {
          if (held.address.ipv6 ? waiter.ipv6 : waiter.ipv4) {
            addresses.push_back(held.address);
          }
        }
      }
      if (!all && !(settled && !addresses.empty()) && (waiter.until > now) && !links_.empty()) {
        return false;
      }
      done.push_back([found = std::move(waiter.found),
                      exists = (known != hosts_.end()) && known->second.known(now),
                      addresses = std::move(addresses)] { found(exists, addresses); });
      return true;
    });
    if (finding.waiters.empty()) {
      at = finding_.erase(at);
      continue;
    }

    if (finding.next <= now) {
      Message message;
      for (auto ipv6 : {false, true}) {
        if ((ipv6 ? finding.ipv6 : finding.ipv4) && !answered(ipv6)) {
          message.questions.push_back({finding.name, ipv6 ? dns::kTypeAaaa : dns::kTypeA,
                                       dns::kClassInternet, finding.asked == 0});
        }
      }
      if (!message.questions.empty()) {
        multicast(message);
      }
      finding.next = (++finding.asked < kQuestions) ? now + kQuestionInterval : kNever;
    }
    ++at;
  }

  // A name nobody asks about is kept while its addresses last.
  std::erase_if(hosts_, [&](const auto &entry) {
    return !finding_.contains(entry.first) && !entry.second.known(now);
  });
  for (const auto &each : done) {
    each();
  }
}

void LocalNames::runBrowsing(Time now) {
  for (auto at = browses_.begin(); at != browses_.end();) {
    auto &browse = at->second;
    if (!browse.watchers && (browse.until <= now)) {
      at = browses_.erase(at);
      continue;
    }

    std::erase_if(browse.instances, [&](const auto &entry) {
      auto expired = entry.second.expires <= now;
      generation_ += (expired && entry.second.located) ? 1 : 0;
      return expired;
    });

    // Where a service is usually comes with its name. It is asked for when it did not.
    for (auto &[key, instance] : browse.instances) {
      if (!instance.located && (instance.asked < kLocates) && (instance.next <= now)) {
        Message message;
        message.questions.push_back(
            {instance.name, dns::kTypeSrv, dns::kClassInternet, instance.asked == 0});
        multicast(message);
        instance.next = now + (kSecond << instance.asked);
        ++instance.asked;
      }
    }

    if (browse.next <= now) {
      // With those known that have most of their time left, which need not answer.
      Message message;
      message.questions.push_back({browse.type, dns::kTypePtr, dns::kClassInternet,
                                   browse.instances.empty() && (browse.interval == kBrowseFirst)});
      size_t size = 0;
      for (const auto &[key, instance] : browse.instances) {
        auto left = static_cast<uint32_t>((instance.expires - now) / kSecond);
        size += 32 + 2 * key.size();
        if ((left >= instance.ttl / 2) && (size <= kMostKnown)) {
          auto record = recordOf(browse.type, dns::kTypePtr, left, false);
          record.target = instance.name;
          message.answers.push_back(std::move(record));
        }
      }
      multicast(message);
      browse.next = now + browse.interval;
      browse.interval = std::min(3 * browse.interval, kBrowseLast);
    }
    ++at;
  }
}

LocalNames::Time LocalNames::run(Time now) {
  runResponder(now);
  runFinding(now);
  runBrowsing(now);

  auto next = next_;
  for (const auto &batch : batches_) {
    next = std::min(next, batch.due);
  }
  for (const auto &[key, finding] : finding_) {
    next = std::min(next, finding.next);
    if ((finding.first != kNever) && (finding.first + kQuestionSettles > now)) {
      next = std::min(next, finding.first + kQuestionSettles);
    }
    for (const auto &waiter : finding.waiters) {
      next = std::min(next, waiter.until);
    }
  }
  for (const auto &[key, browse] : browses_) {
    next = std::min({next, browse.next, browse.until});
    for (const auto &[name, instance] : browse.instances) {
      next = std::min(next, instance.expires);
      if (!instance.located && (instance.asked < kLocates)) {
        next = std::min(next, instance.next);
      }
    }
  }
  return next;
}
} // namespace desktop::network
