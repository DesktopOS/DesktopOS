/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The DNS resolver
 *   Desktop Network Service
 **********************************************************/
#include "resolver.h"

#include "addresses.h"
#include "domains.h"
#include "messages.h"
#include "multicast.h"
#include "stack.h"
#include "tunnel.h"

#include <algorithm>
#include <base/log.h>
#include <base/timer.h>
#include <cstdlib>
#include <ctime>
#include <lwip/ip6_addr.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/priv/nd6_priv.h>
#include <lwip/udp.h>

namespace desktop::network {
namespace {
// The UDP payload the resolver says it can take, in its EDNS record. 1232 bytes fits in one
// packet on any IPv6 path, which is the size DNS Flag Day 2020 settled on.
constexpr uint16_t kExtendedPayload = 1232;

// Each server is asked in turn, twice over, waiting this long each time.
constexpr unsigned kRounds = 2;
constexpr uint64_t kAttemptMicroseconds = 2'000'000;

// However many servers and aliases there are, a question is given up on after this long.
constexpr uint64_t kQuestionMicroseconds = 10'000'000;

// The aliases followed from one name before the chain is taken to be a loop.
constexpr unsigned kMaxAliases = 8;

// How long answers are kept, whatever their records say. A name that does not exist is forgotten
// sooner, so one that is being set up appears quickly.
constexpr uint32_t kMaxSeconds = 3600;
constexpr uint32_t kMaxNegativeSeconds = 300;

constexpr size_t kMaxCached = 1024;

// How long the machines on the links have to answer for a name ending in ".local" before servers
// are asked about it too.
constexpr uint64_t kLinksFirst = 250'000;

// Questions being asked at once, past which a lookup fails at once rather than adding another.
constexpr size_t kMaxAsking = 256;

uint64_t microseconds() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return uint64_t(now.tv_sec) * 1'000'000 + uint64_t(now.tv_nsec) / 1000;
}

bool isLocalhost(const std::string &name) {
  constexpr std::string_view kSuffix = ".localhost";
  return name == "localhost" || (name.size() > kSuffix.size() && name.ends_with(kSuffix));
}

// Whether multicast DNS answers for a name, which is normalized: one ending in ".local" (RFC 6762,
// 3).
bool isLocalName(const std::string &name) {
  constexpr std::string_view kSuffix = ".local";
  return (name.size() > kSuffix.size()) && name.ends_with(kSuffix);
}

// A query for one question, recursion desired. `name` is normalized.
std::vector<uint8_t> query(uint16_t identifier, const std::string &name, uint16_t type,
                           bool extended) {
  dns::Message message;
  message.identifier = identifier;
  message.flags = dns::kFlagRecursionDesired;
  message.questions.push_back({dns::nameOf(name), type});

  // EDNS's OPT record: the root name, the payload size in place of a class, and no options.
  if (extended) {
    dns::Record options;
    options.type = dns::kTypeOpt;
    options.recordClass = kExtendedPayload;
    message.additionals.push_back(std::move(options));
  }
  return dns::write(message);
}

// Whether a reply answers the query sent: its identifier, and its question, which a server
// repeats. A failure reported with no question is accepted, since some servers send their format
// errors that way.
bool answers(const dns::Message &reply, uint16_t identifier, const std::string &name,
             uint16_t type) {
  if ((reply.identifier != identifier) || !reply.response() || (reply.flags & dns::kFlagsOpcode)) {
    return false;
  }
  if (reply.questions.empty()) {
    return reply.code() != dns::kNoError;
  }
  const auto &asked = reply.questions.front();
  return (reply.questions.size() == 1) && (asked.type == type) &&
         (asked.recordClass == dns::kClassInternet) && (dns::text(asked.name) == name);
}

// How long a negative answer may be kept, in seconds, from an SOA in the authority section, or zero
// when there is none.
uint32_t negativeSeconds(const dns::Message &reply) {
  uint32_t seconds = 0;
  for (const auto &record : reply.authorities) {
    // RFC 2308: the lesser of the SOA's TTL and its MINIMUM.
    if ((record.type == dns::kTypeSoa) && (record.recordClass == dns::kClassInternet)) {
      seconds = std::min(record.ttl, record.minimum);
    }
  }
  return seconds;
}

// Whether IPv6 addresses should be tried first: when an interface has a global IPv6 address and a
// router to reach the rest of the world through, as RFC 6724's default policy prefers native IPv6.
// Otherwise IPv4 comes first, including on networks offering only site-local or unique local IPv6,
// whose reach is uncertain.
bool preferIpv6() {
  auto global = false;
  netif *each = nullptr;
  NETIF_FOREACH(each) {
    for (int slot = 0; slot < LWIP_IPV6_NUM_ADDRESSES; ++slot) {
      global |= ip6_addr_isvalid(netif_ip6_addr_state(each, slot)) &&
                ip6_addr_isglobal(netif_ip6_addr(each, slot));
    }
  }

  if (!global) {
    return false;
  }

  for (int slot = 0; slot < LWIP_ND6_NUM_ROUTERS; ++slot) {
    if (default_router_list[slot].neighbor_entry && default_router_list[slot].invalidation_timer) {
      return true;
    }
  }
  return false;
}

// The addresses the host name stands for: those of every interface that is up with its link up,
// tunnels' included, the default interface's first. Loopback addresses are localhost's, an IPv6
// link-local address means nothing without its interface, which an answer cannot carry, and an
// IPv6 address that is not preferred is not for new connections, so those are left out. IPv4 comes
// first unless preferIpv6() says otherwise, as it does for answers from servers.
std::vector<ip_addr_t> ownAddresses() {
  std::vector<ip_addr_t> ipv4;
  std::vector<ip_addr_t> ipv6;
  auto keep = [](std::vector<ip_addr_t> &into, const ip_addr_t &address) {
    if (std::none_of(into.begin(), into.end(),
                     [&](const auto &known) { return ip_addr_eq(&known, &address); })) {
      into.push_back(address);
    }
  };
  auto add = [&](const netif *each) {
    if (!each || !netif_is_up(each) || !netif_is_link_up(each)) {
      return;
    }
    if (const auto *address = netif_ip_addr4(each);
        !ip_addr_isany(address) && !ip_addr_isloopback(address)) {
      keep(ipv4, *address);
    }
    for (int slot = 0; slot < LWIP_IPV6_NUM_ADDRESSES; ++slot) {
      const auto *address = netif_ip6_addr(each, slot);
      if (ip6_addr_ispreferred(netif_ip6_addr_state(each, slot)) &&
          !ip6_addr_islinklocal(address) && !ip6_addr_isloopback(address)) {
        keep(ipv6, *netif_ip_addr6(each, slot));
      }
    }
  };

  add(netif_default);
  netif *each = nullptr;
  NETIF_FOREACH(each) {
    if (each != netif_default) {
      add(each);
    }
  }

  auto ipv6First = preferIpv6();
  auto &first = ipv6First ? ipv6 : ipv4;
  auto &second = ipv6First ? ipv4 : ipv6;
  first.insert(first.end(), second.begin(), second.end());
  return first;
}
} // namespace

bool parseDnsServer(const std::string &text, DnsServer &server) {
  std::string host = text;
  std::string port;
  if (!text.empty() && text.front() == '[') {
    auto close = text.find(']');
    if (close == std::string::npos || (close + 1 != text.size() && text[close + 1] != ':')) {
      return false;
    }
    host = text.substr(1, close - 1);
    port = close + 1 == text.size() ? "" : text.substr(close + 2);
    if (close + 1 != text.size() && port.empty()) {
      return false;
    }
  } else if (std::count(text.begin(), text.end(), ':') == 1) {
    auto colon = text.find(':');
    host = text.substr(0, colon);
    port = text.substr(colon + 1);
    if (port.empty()) {
      return false;
    }
  }

  DnsServer parsed;
  if (!ipaddr_aton(host.c_str(), &parsed.address) || ip_addr_isany_val(parsed.address)) {
    return false;
  }

  // A link-local server needs an interface to be reached through, which this form cannot name.
  if (IP_IS_V6_VAL(parsed.address) && ip6_addr_has_scope(ip_2_ip6(&parsed.address), IP6_UNKNOWN)) {
    return false;
  }

  if (!port.empty()) {
    char *end = nullptr;
    auto number = strtoul(port.c_str(), &end, 10);
    if (*end || !number || number > 65535) {
      return false;
    }
    parsed.port = static_cast<uint16_t>(number);
  }

  server = parsed;
  return true;
}

const std::vector<DnsServer> &NameServers::serversFor(const std::string &name, bool outside,
                                                      bool *joined) const {
  const TunnelNames *chosen = nullptr;
  size_t longest = 0;
  if (!outside) {
    for (const auto &tunnel : tunnels) {
      if (tunnel->servers.empty()) {
        continue;
      }
      auto length = longestDomain(name, tunnel->domains);
      if (length > longest || (!chosen && tunnel->domains.empty())) {
        chosen = tunnel.get();
        longest = length;
      }
    }
  }
  if (joined) {
    *joined = longest != 0;
  }
  return chosen ? chosen->servers : devices;
}

std::vector<std::string> NameServers::search() const {
  std::vector<std::string> domains;
  for (const auto &tunnel : tunnels) {
    for (const auto &domain : tunnel->search) {
      if (std::find(domains.begin(), domains.end(), domain) == domains.end()) {
        domains.push_back(domain);
      }
    }
  }
  return domains;
}

struct Resolver::Question {
  explicit Question(base::Executor &executor) : done(executor) {}

  // Normalized.
  std::string name;
  uint16_t type = 0;
  bool outside = false;

  bool finished = false;
  base::Waiters done;

  // kSuccess with records, or none when the name exists without records of this type; kNotFound
  // when the name does not exist; otherwise why no server answered.
  SystemCallError status = SystemCallError::kSuccess;
  std::string canonicalName;
  std::vector<ip_addr_t> addresses;
  std::string target;

  // How long the answer may be kept, the least of its records' TTLs, and when that ends on the
  // monotonic clock in microseconds.
  uint32_t seconds = 0;
  uint64_t expires = 0;
};

// One query sent to one server. The receive callback keeps the first reply that answers it and
// fires the timer early, which wakes the coroutine waiting on it.
struct Resolver::Attempt {
  base::Timer timer = base::Timer::create();
  udp_pcb *pcb = nullptr;
  DnsServer server;
  uint16_t identifier = 0;
  std::string name;
  uint16_t type = 0;
  dns::Message reply;
  // Whether all of the reply read, or it said it had been cut short.
  bool whole = false;
  bool answered = false;

  ~Attempt() {
    if (pcb) {
      udp_remove(pcb);
    }
  }
};

namespace {
void received(void *state, udp_pcb *, pbuf *packet, const ip_addr_t *source, u16_t port) {
  auto &attempt = *static_cast<Resolver::Attempt *>(state);
  if (!attempt.answered && port == attempt.server.port &&
      ip_addr_eq(source, &attempt.server.address)) {
    std::vector<uint8_t> bytes(packet->tot_len);
    pbuf_copy_partial(packet, bytes.data(), packet->tot_len, 0);
    dns::Message reply;
    auto whole = dns::read(bytes, reply);
    if (answers(reply, attempt.identifier, attempt.name, attempt.type)) {
      attempt.whole = whole || reply.truncated();
      attempt.reply = std::move(reply);
      attempt.answered = true;
      attempt.timer.setAfter(std::chrono::microseconds(0));
    }
  }
  pbuf_free(packet);
}
} // namespace

Resolver::Resolver(Stack &stack, Multicast &multicast, Servers servers, HostName hostName)
    : stack_(stack), multicast_(multicast), servers_(std::move(servers)),
      hostName_(std::move(hostName)) {}

Resolver::~Resolver() = default;

void Resolver::prune(const NameServers &servers) {
  if (servers != cachedFor_) {
    cachedFor_ = servers;
    cache_.clear();
    return;
  }

  auto now = microseconds();
  std::erase_if(cache_, [&](const auto &entry) {
    return entry.second->finished && entry.second->expires <= now;
  });

  for (auto entry = cache_.begin(); cache_.size() > kMaxCached && entry != cache_.end();) {
    entry = entry->second->finished ? cache_.erase(entry) : std::next(entry);
  }
}

base::Async<std::shared_ptr<Resolver::Question>> Resolver::ask(const std::string &name,
                                                               uint16_t type, bool outside) {
  auto servers = servers_();
  prune(servers);

  Key key{name, type, outside};
  std::shared_ptr<Question> question;
  if (auto found = cache_.find(key); found != cache_.end()) {
    question = found->second;
  } else {
    question = std::make_shared<Question>(stack_.executor());
    question->name = name;
    question->type = type;
    question->outside = outside;
    if (servers.serversFor(name, outside).empty()) {
      question->status = SystemCallError::kNotReady;
      question->finished = true;
    } else if (asking_ >= kMaxAsking) {
      question->status = SystemCallError::kNoMemory;
      question->finished = true;
    } else {
      cache_[key] = question;
      ++asking_;
      stack_.executor().spawn(askServers(question));
    }
  }

  while (!question->finished) {
    co_await question->done;
  }
  co_return question;
}

base::Async<Resolver::Outcome> Resolver::attempt(Question &question, const DnsServer &server,
                                                 uint64_t timeout, bool extended) {
  // Its name is the one being asked now, which differs from the question's after an alias.
  auto sent = std::make_shared<Attempt>();
  sent->server = server;
  sent->name = question.canonicalName;
  sent->type = question.type;
  sent->identifier = static_cast<uint16_t>(desktopLwipRandom());

  auto version = IP_GET_TYPE(&server.address);
  sent->pcb = udp_new_ip_type(version);
  if (!sent->pcb) {
    co_return Outcome::kFailed;
  }

  // A source port chosen at random, as well as the identifier, so a forged reply has to guess
  // both (RFC 5452).
  auto any = version == IPADDR_TYPE_V6 ? IP6_ADDR_ANY : IP4_ADDR_ANY;
  auto bound = false;
  for (unsigned tries = 0; tries < 8 && !bound; ++tries) {
    auto port = static_cast<uint16_t>(49152 + desktopLwipRandom() % 16384);
    bound = udp_bind(sent->pcb, any, port) == ERR_OK;
  }
  if (!bound && udp_bind(sent->pcb, any, 0) != ERR_OK) {
    co_return Outcome::kFailed;
  }
  udp_recv(sent->pcb, received, sent.get());

  auto message = query(sent->identifier, sent->name, sent->type, extended);
  auto packet = pbuf_alloc(PBUF_TRANSPORT, static_cast<u16_t>(message.size()), PBUF_RAM);
  if (!packet) {
    co_return Outcome::kFailed;
  }
  pbuf_take(packet, message.data(), static_cast<u16_t>(message.size()));
  err_t error = ERR_OK;
  {
    OutsideTunnels routing(question.outside);
    error = udp_sendto(sent->pcb, packet, &server.address, server.port);
  }
  pbuf_free(packet);
  stack_.poke();
  if (error != ERR_OK) {
    co_return Outcome::kFailed;
  }

  sent->timer.setAfter(std::chrono::microseconds(timeout));
  (void)co_await base::Awaitable(stack_.executor(), sent->timer.handle());
  udp_remove(std::exchange(sent->pcb, nullptr));
  if (!sent->answered) {
    co_return Outcome::kNoReply;
  }

  const auto &response = sent->reply;
  if (!sent->whole) {
    co_return Outcome::kFailed;
  }

  // A server that does not understand EDNS may say so with a format error; it is asked again
  // without.
  if (response.code() == dns::kFormatError && extended) {
    co_return co_await attempt(question, server, timeout, false);
  }

  // Anything but an answer or a name that does not exist is this server failing, and the next is
  // asked. So is a truncated reply with no answers: TCP, which would carry the rest, is not used.
  if ((response.code() != dns::kNoError && response.code() != dns::kNameError) ||
      (response.truncated() && response.answers.empty())) {
    co_return Outcome::kFailed;
  }

  // The answer: aliases from the name asked, then the records of the type asked belonging to
  // the name they end at.
  auto name = question.canonicalName;
  for (unsigned hops = 0; hops < kMaxAliases; ++hops) {
    auto alias = std::find_if(response.answers.begin(), response.answers.end(), [&](auto &record) {
      return record.type == dns::kTypeCname && record.recordClass == dns::kClassInternet &&
             dns::text(record.owner) == name;
    });
    if (alias == response.answers.end()) {
      break;
    }
    name = dns::text(alias->target);
    question.seconds = std::min(question.seconds, alias->ttl);
  }

  auto found = false;
  for (const auto &record : response.answers) {
    if (record.type != question.type || record.recordClass != dns::kClassInternet ||
        dns::text(record.owner) != name) {
      continue;
    }
    found = true;
    question.seconds = std::min(question.seconds, record.ttl);
    if (record.type == dns::kTypePtr) {
      if (question.target.empty()) {
        question.target = dns::text(record.target);
      }
    } else {
      question.addresses.push_back(lwipAddress(record.address));
    }
  }

  // An answer ending at an alias whose records it does not hold is not final: askServers asks
  // about the alias next, and that answer decides how long this is kept.
  question.canonicalName = name;
  question.status = SystemCallError::kSuccess;
  if (!found) {
    if (response.code() == dns::kNameError) {
      question.status = SystemCallError::kNotFound;
    }
    if (response.code() == dns::kNameError || name == sent->name) {
      question.seconds =
          std::min({question.seconds, negativeSeconds(response), kMaxNegativeSeconds});
    }
  }
  co_return Outcome::kAnswered;
}

base::Task Resolver::askServers(std::shared_ptr<Question> question) {
  auto deadline = microseconds() + kQuestionMicroseconds;
  question->canonicalName = question->name;
  question->seconds = kMaxSeconds;

  // Each pass asks for one name: the question's, then each alias whose records the previous
  // answer did not include.
  for (unsigned hops = 0; hops <= kMaxAliases; ++hops) {
    auto asked = question->canonicalName;
    auto reason = SystemCallError::kNotReady;
    auto answered = false;
    for (unsigned round = 0; round < kRounds && !answered; ++round) {
      // The servers are found again for each attempt. An alias may lead into a tunnel's domain or
      // out of one, and a tunnel that went while its server was waited for has taken its routes
      // along, so asking that server again would tell another network the name.
      for (size_t index = 0; !answered; ++index) {
        auto current = servers_();
        const auto &servers = current.serversFor(asked, question->outside);
        if (index >= servers.size()) {
          break;
        }
        auto now = microseconds();
        if (now >= deadline) {
          reason = reason == SystemCallError::kNotReady ? SystemCallError::kTimedOut : reason;
          break;
        }
        auto server = servers[index];
        switch (co_await attempt(*question, server, std::min(kAttemptMicroseconds, deadline - now),
                                 true)) {
        case Outcome::kAnswered:
          answered = true;
          break;
        case Outcome::kFailed:
          reason = SystemCallError::kUnexpected;
          break;
        case Outcome::kNoReply:
          if (reason != SystemCallError::kUnexpected) {
            reason = SystemCallError::kTimedOut;
          }
          break;
        }
      }
    }

    if (!answered) {
      question->status = reason;
      break;
    }

    if (question->status != SystemCallError::kSuccess || !question->addresses.empty() ||
        !question->target.empty() || question->canonicalName == asked) {
      break;
    }
  }

  // Failures are not kept: the next lookup asks again.
  auto keep = question->status == SystemCallError::kSuccess ||
              question->status == SystemCallError::kNotFound;
  question->expires = keep ? microseconds() + uint64_t{question->seconds} * 1'000'000 : 0;
  question->finished = true;
  --asking_;
  if (!keep) {
    auto entry = cache_.find({question->name, question->type, question->outside});
    if (entry != cache_.end() && entry->second == question) {
      cache_.erase(entry);
    }
  }
  question->done.notify();
}

base::Async<SystemCallError> Resolver::resolve(std::string name, bool ipv4, bool ipv6, Found &found,
                                               Asker asker) {
  if (!ipv4 && !ipv6) {
    co_return SystemCallError::kInvalid;
  }

  ip_addr_t numeric{};
  if (ipaddr_aton(name.c_str(), &numeric)) {
    if (IP_IS_V6_VAL(numeric) ? !ipv6 : !ipv4) {
      co_return SystemCallError::kNotFound;
    }
    found.canonicalName = name;
    found.addresses.push_back(numeric);
    co_return SystemCallError::kSuccess;
  }

  auto whole = name.ends_with('.');
  if (!normalizeName(name)) {
    co_return SystemCallError::kInvalid;
  }

  // RFC 6761: localhost and the names under it are this machine, and are never asked about.
  if (isLocalhost(name)) {
    found.canonicalName = name;
    if (ipv4) {
      found.addresses.push_back(IPADDR4_INIT(PP_HTONL(0x7f000001ul)));
    }
    if (ipv6) {
      found.addresses.push_back(IPADDR6_INIT_HOST(0, 0, 0, 1));
    }
    co_return SystemCallError::kSuccess;
  }

  // The host name is this machine too, and is never asked about either: its addresses of the
  // families asked for, or while it has none of them, loopback's, so that a program can always find
  // its own machine by name (services/network.md#the-host-name). So is the name other machines on
  // the local network find it by.
  auto own = hostName_();
  auto local = (multicast_.hostName().empty() ? own : multicast_.hostName()) + ".local";
  auto is = [&](std::string known) { return normalizeName(known) && (known == name); };
  if (!own.empty() && (is(own) || is(local))) {
    found.canonicalName = is(own) ? own : local;
    for (const auto &address : ownAddresses()) {
      if (IP_IS_V6_VAL(address) ? ipv6 : ipv4) {
        found.addresses.push_back(address);
      }
    }
    if (found.addresses.empty()) {
      if (ipv4) {
        found.addresses.push_back(IPADDR4_INIT(PP_HTONL(0x7f000001ul)));
      }
      if (ipv6) {
        found.addresses.push_back(IPADDR6_INIT_HOST(0, 0, 0, 1));
      }
    }
    co_return SystemCallError::kSuccess;
  }

  // The first of the names it may stand for that exists, even without an address of those families:
  // a program that asks about each family apart must not be given two hosts' addresses. One that
  // may not be asked about is passed over, and after one that could not be answered the next is
  // still tried, though if none exists that failure is the answer, since the name may yet be found.
  auto status = SystemCallError::kAccessDenied;
  auto search = asker.outside ? std::vector<std::string>{} : servers_().search();
  for (const auto &each : namesFor(name, whole, search)) {
    if (!mayAsk(each, asker)) {
      continue;
    }
    auto exists = false;
    auto answer = co_await lookUpAnywhere(each, ipv4, ipv6, asker, found, exists);
    if (exists) {
      if (asker.hosts && asker.hosts->mayLookUp(each)) {
        for (const auto &address : found.addresses) {
          asker.hosts->found(addressOf(address));
        }
      }
      co_return answer;
    }
    if (status == SystemCallError::kAccessDenied || status == SystemCallError::kNotFound) {
      status = answer;
    }
  }
  co_return status;
}

bool Resolver::mayAskServers(const std::string &name, const Asker &asker) const {
  auto joined = false;
  (void)servers_().serversFor(name, asker.outside, &joined);
  return asker.internet || (asker.local && joined) || (asker.hosts && asker.hosts->mayLookUp(name));
}

bool Resolver::mayAsk(const std::string &name, const Asker &asker) const {
  return mayAskServers(name, asker) || (asker.local && isLocalName(name));
}

// One lookup of a name both the links' machines and the servers may have.
struct Resolver::Race {
  explicit Race(base::Executor &executor) : changed(executor) {}

  struct Runner {
    bool done = false;
    bool exists = false;
    SystemCallError status = SystemCallError::kNotFound;
    Found found;
  };

  base::Waiters changed;
  Runner links;
  Runner servers;
  // Fires once the links have had their start, or as soon as they have answered.
  base::Timer started = base::Timer::create();
};

base::Task Resolver::askLinks(std::shared_ptr<Race> race, std::string name, bool ipv4, bool ipv6) {
  auto &runner = race->links;
  runner.status = co_await multicast_.find(name, ipv4, ipv6, runner.found.addresses, runner.exists);
  runner.found.canonicalName = name;
  // IPv4 first unless preferIpv6() says otherwise, as for answers from servers.
  auto ipv6First = preferIpv6();
  std::stable_partition(runner.found.addresses.begin(), runner.found.addresses.end(),
                        [&](const auto &address) { return IP_IS_V6_VAL(address) == ipv6First; });
  runner.done = true;
  race->started.setAfter(std::chrono::microseconds(0));
  race->changed.notify();
}

base::Task Resolver::askServersToo(std::shared_ptr<Race> race, std::string name, bool ipv4,
                                   bool ipv6, bool outside) {
  race->started.setAfter(std::chrono::microseconds(kLinksFirst));
  (void)co_await base::Awaitable(stack_.executor(), race->started.handle());
  auto &runner = race->servers;
  if (!race->links.exists) {
    runner.status = co_await lookUp(name, ipv4, ipv6, outside, runner.found, runner.exists);
  }
  runner.done = true;
  race->changed.notify();
}

base::Async<SystemCallError> Resolver::lookUpAnywhere(std::string name, bool ipv4, bool ipv6,
                                                      Asker asker, Found &found, bool &exists) {
  // A tunnel that says it has the names under a domain is asked alone, as about any other.
  auto joined = false;
  (void)servers_().serversFor(name, asker.outside, &joined);
  if (!isLocalName(name) || joined || !asker.local) {
    co_return co_await lookUp(name, ipv4, ipv6, asker.outside, found, exists);
  }

  auto race = std::make_shared<Race>(stack_.executor());
  auto both = mayAskServers(name, asker);
  if (both) {
    stack_.executor().spawn(askServersToo(race, name, ipv4, ipv6, asker.outside));
  }
  race->servers.done = !both;
  stack_.executor().spawn(askLinks(race, name, ipv4, ipv6));
  while (!race->links.exists && !race->servers.exists &&
         (!race->links.done || !race->servers.done)) {
    co_await race->changed;
  }

  const auto &first = race->links.exists ? race->links : race->servers;
  exists = first.exists;
  found = first.found;
  // Having no server to ask is no failure when the links could be asked.
  co_return (!exists && (first.status == SystemCallError::kNotReady)) ? SystemCallError::kNotFound
                                                                      : first.status;
}

base::Async<SystemCallError> Resolver::lookUp(std::string name, bool ipv4, bool ipv6, bool outside,
                                              Found &found, bool &exists) {
  // Both families are asked about at once.
  auto first = ask(name, ipv4 ? dns::kTypeA : dns::kTypeAaaa, outside);
  std::shared_ptr<Question> second;
  if (ipv4 && ipv6) {
    second = co_await ask(name, dns::kTypeAaaa, outside);
  }
  auto answered = co_await first;

  std::vector<std::shared_ptr<Question>> questions{answered};
  if (second) {
    questions.push_back(second);
  }
  if (preferIpv6()) {
    std::reverse(questions.begin(), questions.end());
  }

  // Any addresses are an answer, and a name that does not exist in either family is not found.
  // Otherwise a failure in either family means the lookup may yet succeed.
  auto status = SystemCallError::kNotFound;
  for (const auto &question : questions) {
    exists = exists || question->status == SystemCallError::kSuccess;
    for (const auto &address : question->addresses) {
      if (std::none_of(found.addresses.begin(), found.addresses.end(),
                       [&](const auto &known) { return ip_addr_eq(&known, &address); })) {
        found.addresses.push_back(address);
      }
    }
    if (found.canonicalName.empty() && !question->addresses.empty()) {
      found.canonicalName = question->canonicalName;
    }
    if (question->status != SystemCallError::kSuccess &&
        question->status != SystemCallError::kNotFound) {
      status = question->status;
    }
  }

  co_return found.addresses.empty() ? status : SystemCallError::kSuccess;
}

base::Async<SystemCallError> Resolver::resolveAddress(ip_addr_t address, std::string &name,
                                                      Asker asker) {
  if ((IP_IS_V4_VAL(address) && ip4_addr_isloopback(ip_2_ip4(&address))) ||
      (IP_IS_V6_VAL(address) && ip6_addr_isloopback(ip_2_ip6(&address)))) {
    name = "localhost";
    co_return SystemCallError::kSuccess;
  }

  // This machine's own addresses are named for the host name, as loopback's are for localhost.
  if (auto own = hostName_(); !own.empty()) {
    auto addresses = ownAddresses();
    if (std::any_of(addresses.begin(), addresses.end(),
                    [&](const auto &known) { return ip_addr_eq(&known, &address); })) {
      name = own;
      co_return SystemCallError::kSuccess;
    }
  }

  auto reverse = dns::text(dns::reverseOf(addressOf(address)));
  if (!mayAsk(reverse, asker)) {
    co_return SystemCallError::kAccessDenied;
  }
  auto question = co_await ask(reverse, dns::kTypePtr, asker.outside);
  if (question->status != SystemCallError::kSuccess) {
    co_return question->status;
  }
  if (question->target.empty()) {
    co_return SystemCallError::kNotFound;
  }
  name = question->target;
  co_return SystemCallError::kSuccess;
}
} // namespace desktop::network
