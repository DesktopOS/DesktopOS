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
#include "stack.h"
#include "tunnel.h"

#include <algorithm>
#include <base/log.h>
#include <base/timer.h>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <lwip/ip6_addr.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/priv/nd6_priv.h>
#include <lwip/udp.h>

namespace desktop::network {
namespace {
constexpr uint16_t kTypeA = 1;
constexpr uint16_t kTypeCname = 5;
constexpr uint16_t kTypeSoa = 6;
constexpr uint16_t kTypePtr = 12;
constexpr uint16_t kTypeAaaa = 28;
constexpr uint16_t kTypeOpt = 41;
constexpr uint16_t kClassInternet = 1;

constexpr uint8_t kNoError = 0;
constexpr uint8_t kFormatError = 1;
constexpr uint8_t kNameError = 3;

constexpr size_t kHeaderSize = 12;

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

// Questions being asked at once, past which a lookup fails at once rather than adding another.
constexpr size_t kMaxAsking = 256;

uint64_t microseconds() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return uint64_t(now.tv_sec) * 1'000'000 + uint64_t(now.tv_nsec) / 1000;
}

char lower(char character) {
  return (character >= 'A' && character <= 'Z') ? static_cast<char>(character - 'A' + 'a')
                                                : character;
}

bool isLocalhost(const std::string &name) {
  constexpr std::string_view kSuffix = ".localhost";
  return name == "localhost" || (name.size() > kSuffix.size() && name.ends_with(kSuffix));
}

void put16(std::vector<uint8_t> &into, uint16_t value) {
  into.push_back(static_cast<uint8_t>(value >> 8));
  into.push_back(static_cast<uint8_t>(value));
}

uint16_t get16(const uint8_t *at) { return static_cast<uint16_t>((at[0] << 8) | at[1]); }

uint32_t get32(const uint8_t *at) {
  return (uint32_t{at[0]} << 24) | (uint32_t{at[1]} << 16) | (uint32_t{at[2]} << 8) | at[3];
}

// A query for one question, recursion desired. `name` is normalized.
std::vector<uint8_t> query(uint16_t identifier, const std::string &name, uint16_t type,
                           bool extended) {
  std::vector<uint8_t> message;
  put16(message, identifier);
  put16(message, 0x0100);
  put16(message, 1);
  put16(message, 0);
  put16(message, 0);
  put16(message, extended ? 1 : 0);

  size_t start = 0;
  while (start <= name.size()) {
    auto end = name.find('.', start);
    if (end == std::string::npos) {
      end = name.size();
    }
    message.push_back(static_cast<uint8_t>(end - start));
    message.insert(message.end(), name.begin() + static_cast<ptrdiff_t>(start),
                   name.begin() + static_cast<ptrdiff_t>(end));
    start = end + 1;
  }
  message.push_back(0);
  put16(message, type);
  put16(message, kClassInternet);

  // EDNS's OPT record: the root name, the payload size in place of a class, and no options.
  if (extended) {
    message.push_back(0);
    put16(message, kTypeOpt);
    put16(message, kExtendedPayload);
    put16(message, 0);
    put16(message, 0);
    put16(message, 0);
  }
  return message;
}

// Reads a possibly compressed name at `offset`, leaving `offset` after it, lowercased. False if it
// runs off the message, loops, or is too long to be a name.
bool readName(const std::vector<uint8_t> &message, size_t &offset, std::string &name) {
  name.clear();
  auto at = offset;
  auto jumped = false;
  unsigned jumps = 0;
  for (;;) {
    if (at >= message.size()) {
      return false;
    }

    auto length = message[at];
    if ((length & 0xc0) == 0xc0) {
      if (at + 1 >= message.size() || ++jumps > 64) {
        return false;
      }
      if (!jumped) {
        offset = at + 2;
        jumped = true;
      }
      at = static_cast<size_t>(((length & 0x3f) << 8) | message[at + 1]);
      continue;
    }

    if (length & 0xc0) {
      return false;
    }

    if (!length) {
      if (!jumped) {
        offset = at + 1;
      }
      return true;
    }

    if (at + 1 + length > message.size()) {
      return false;
    }
    if (!name.empty()) {
      name += '.';
    }
    for (size_t index = 0; index < length; ++index) {
      name += lower(static_cast<char>(message[at + 1 + index]));
    }
    if (name.size() > 255) {
      return false;
    }
    at += 1 + length;
  }
}

struct Record {
  std::string owner;
  uint16_t type = 0;
  uint32_t ttl = 0;
  // CNAME's and PTR's target.
  std::string target;
  // A's and AAAA's address.
  ip_addr_t address{};
  // SOA's MINIMUM, which bounds how long a negative answer is kept.
  uint32_t minimum = 0;
};

struct Response {
  uint8_t code = 0;
  bool truncated = false;
  std::vector<Record> answers;
  // From an SOA in the authority section, which says how long a negative answer may be kept. Zero
  // when there was none.
  uint32_t negativeSeconds = 0;
};

// Reads one resource record at `offset`. Types the resolver does not use are skipped with their
// fields unread.
bool readRecord(const std::vector<uint8_t> &message, size_t &offset, Record &record) {
  if (!readName(message, offset, record.owner) || offset + 10 > message.size()) {
    return false;
  }

  record.type = get16(&message[offset]);
  auto recordClass = get16(&message[offset + 2]);
  record.ttl = get32(&message[offset + 4]);
  // RFC 2181: a TTL with its top bit set is zero.
  if (record.ttl & 0x80000000u) {
    record.ttl = 0;
  }
  auto length = get16(&message[offset + 8]);
  offset += 10;
  if (offset + length > message.size()) {
    return false;
  }

  auto data = offset;
  offset += length;
  if (recordClass != kClassInternet) {
    record.type = 0;
    return true;
  }

  switch (record.type) {
  case kTypeA:
    if (length != 4) {
      return false;
    }
    IP_SET_TYPE_VAL(record.address, IPADDR_TYPE_V4);
    memcpy(&ip_2_ip4(&record.address)->addr, &message[data], 4);
    return true;
  case kTypeAaaa:
    if (length != 16) {
      return false;
    }
    IP_SET_TYPE_VAL(record.address, IPADDR_TYPE_V6);
    memcpy(ip_2_ip6(&record.address)->addr, &message[data], 16);
    ip6_addr_clear_zone(ip_2_ip6(&record.address));
    return true;
  case kTypeCname:
  case kTypePtr:
    return readName(message, data, record.target) && data <= offset;
  case kTypeSoa: {
    std::string ignored;
    if (!readName(message, data, ignored) || !readName(message, data, ignored) ||
        data + 20 > offset) {
      return false;
    }
    record.minimum = get32(&message[data + 16]);
    return true;
  }
  default:
    return true;
  }
}

// Whether a reply answers the query sent: its identifier, and its question, which a server
// repeats. A failure reported with no question is accepted, since some servers send their format
// errors that way.
bool answers(const std::vector<uint8_t> &reply, uint16_t identifier, const std::string &name,
             uint16_t type) {
  if (reply.size() < kHeaderSize || get16(&reply[0]) != identifier) {
    return false;
  }

  auto flags = get16(&reply[2]);
  // A response, to a standard query.
  if (!(flags & 0x8000) || (flags & 0x7800)) {
    return false;
  }

  auto questions = get16(&reply[4]);
  if (!questions) {
    return (flags & 0x000f) != kNoError;
  }
  if (questions != 1) {
    return false;
  }

  size_t offset = kHeaderSize;
  std::string asked;
  return readName(reply, offset, asked) && offset + 4 <= reply.size() && asked == name &&
         get16(&reply[offset]) == type && get16(&reply[offset + 2]) == kClassInternet;
}

bool parse(const std::vector<uint8_t> &reply, Response &response) {
  auto flags = get16(&reply[2]);
  response.code = static_cast<uint8_t>(flags & 0x000f);
  response.truncated = flags & 0x0200;

  size_t offset = kHeaderSize;
  std::string ignored;
  for (unsigned index = 0; index < get16(&reply[4]); ++index) {
    if (!readName(reply, offset, ignored) || offset + 4 > reply.size()) {
      return false;
    }
    offset += 4;
  }

  for (unsigned index = 0; index < get16(&reply[6]); ++index) {
    Record record;
    if (!readRecord(reply, offset, record)) {
      // What a truncated reply holds is used as far as it reads.
      return response.truncated;
    }
    response.answers.push_back(std::move(record));
  }

  for (unsigned index = 0; index < get16(&reply[8]); ++index) {
    Record record;
    if (!readRecord(reply, offset, record)) {
      break;
    }
    // RFC 2308: a negative answer is kept for the lesser of the SOA's TTL and its MINIMUM.
    if (record.type == kTypeSoa) {
      response.negativeSeconds = std::min(record.ttl, record.minimum);
    }
  }
  return true;
}

// "d.c.b.a.in-addr.arpa" or the IPv6 nibbles under "ip6.arpa".
std::string reverseName(const ip_addr_t &address) {
  std::string name;
  char part[8];
  if (IP_IS_V6_VAL(address)) {
    auto bytes = reinterpret_cast<const uint8_t *>(ip_2_ip6(&address)->addr);
    for (int index = 15; index >= 0; --index) {
      snprintf(part, sizeof(part), "%x.%x.", bytes[index] & 0xf, bytes[index] >> 4);
      name += part;
    }
    return name + "ip6.arpa";
  }

  auto bytes = reinterpret_cast<const uint8_t *>(&ip_2_ip4(&address)->addr);
  for (int index = 3; index >= 0; --index) {
    snprintf(part, sizeof(part), "%u.", bytes[index]);
    name += part;
  }
  return name + "in-addr.arpa";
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
  std::vector<uint8_t> reply;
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
    std::vector<uint8_t> reply(packet->tot_len);
    pbuf_copy_partial(packet, reply.data(), packet->tot_len, 0);
    if (answers(reply, attempt.identifier, attempt.name, attempt.type)) {
      attempt.reply = std::move(reply);
      attempt.answered = true;
      attempt.timer.setAfter(std::chrono::microseconds(0));
    }
  }
  pbuf_free(packet);
}
} // namespace

Resolver::Resolver(Stack &stack, Servers servers, HostName hostName)
    : stack_(stack), servers_(std::move(servers)), hostName_(std::move(hostName)) {}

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

  Response response;
  if (!parse(sent->reply, response)) {
    co_return Outcome::kFailed;
  }

  // A server that does not understand EDNS may say so with a format error; it is asked again
  // without.
  if (response.code == kFormatError && extended) {
    co_return co_await attempt(question, server, timeout, false);
  }

  // Anything but an answer or a name that does not exist is this server failing, and the next is
  // asked. So is a truncated reply with no answers: TCP, which would carry the rest, is not used.
  if ((response.code != kNoError && response.code != kNameError) ||
      (response.truncated && response.answers.empty())) {
    co_return Outcome::kFailed;
  }

  // The answer: aliases from the name asked, then the records of the type asked belonging to
  // the name they end at.
  auto name = question.canonicalName;
  for (unsigned hops = 0; hops < kMaxAliases; ++hops) {
    auto alias = std::find_if(response.answers.begin(), response.answers.end(), [&](auto &record) {
      return record.type == kTypeCname && record.owner == name;
    });
    if (alias == response.answers.end()) {
      break;
    }
    name = alias->target;
    question.seconds = std::min(question.seconds, alias->ttl);
  }

  auto found = false;
  for (const auto &record : response.answers) {
    if (record.type != question.type || record.owner != name) {
      continue;
    }
    found = true;
    question.seconds = std::min(question.seconds, record.ttl);
    if (record.type == kTypePtr) {
      if (question.target.empty()) {
        question.target = record.target;
      }
    } else {
      question.addresses.push_back(record.address);
    }
  }

  // An answer ending at an alias whose records it does not hold is not final: askServers asks
  // about the alias next, and that answer decides how long this is kept.
  question.canonicalName = name;
  question.status = SystemCallError::kSuccess;
  if (!found) {
    if (response.code == kNameError) {
      question.status = SystemCallError::kNotFound;
    }
    if (response.code == kNameError || name == sent->name) {
      question.seconds =
          std::min({question.seconds, response.negativeSeconds, kMaxNegativeSeconds});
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
  // its own machine by name (services/network.md#the-host-name).
  auto own = hostName_();
  auto key = own;
  if (!own.empty() && normalizeName(key) && key == name) {
    found.canonicalName = own;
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
    auto answer = co_await lookUp(each, ipv4, ipv6, asker.outside, found, exists);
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

bool Resolver::mayAsk(const std::string &name, const Asker &asker) const {
  auto joined = false;
  (void)servers_().serversFor(name, asker.outside, &joined);
  return asker.internet || (asker.local && joined) || (asker.hosts && asker.hosts->mayLookUp(name));
}

base::Async<SystemCallError> Resolver::lookUp(std::string name, bool ipv4, bool ipv6, bool outside,
                                              Found &found, bool &exists) {
  // Both families are asked about at once.
  auto first = ask(name, ipv4 ? kTypeA : kTypeAaaa, outside);
  std::shared_ptr<Question> second;
  if (ipv4 && ipv6) {
    second = co_await ask(name, kTypeAaaa, outside);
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

  auto reverse = reverseName(address);
  if (!mayAsk(reverse, asker)) {
    co_return SystemCallError::kAccessDenied;
  }
  auto question = co_await ask(reverse, kTypePtr, asker.outside);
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
