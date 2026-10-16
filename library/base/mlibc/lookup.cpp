/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Host name lookups
 *   Desktop Base Library
 **********************************************************/
#include <arpa/inet.h>
#include <base/files.h>
#include <mlibc/lookup.hpp>
#include <netdb.h>
#include <string.h>

// mlibc's lookups, in place of its options/posix/generic/lookup.cpp. getaddrinfo(),
// gethostbyname() and getnameinfo() try a numeric address, then the hosts file, then DNS. DNS goes
// to the network service's resolver, which knows the servers and keeps answers for every program,
// and there is no hosts file: the resolver answers for localhost itself. See
// services/network.md#name-resolution.
//
// lookup_name_null and lookup_name_ip are mlibc's own, except that the loopback address is in
// network byte order.
namespace mlibc {
namespace {
const desktop::base::FileOperations *resolver() {
  const auto *files = desktop::base::fileOperations();
  return (files && files->resolveName) ? files : nullptr;
}

void found(void *context, int family, const uint8_t *address) {
  dns_addr_buf entry;
  entry.family = family;
  memcpy(entry.addr, address, family == AF_INET6 ? 16 : 4);
  static_cast<lookup_result *>(context)->buf.push(std::move(entry));
}
} // namespace

int lookup_name_dns(struct lookup_result &buf, const char *name,
                    frg::string<MemoryAllocator> &canon_name, int family) {
  const auto *files = resolver();
  if (!files) {
    return -EAI_FAIL;
  }

  char canonical[256] = "";
  if (int error = files->resolveName(name, family, found, &buf, canonical, sizeof(canonical))) {
    return -error;
  }

  if (*canonical) {
    canon_name = frg::string<MemoryAllocator>{canonical, getAllocator()};
  }
  return static_cast<int>(buf.buf.size());
}

// One when the address has a name, and zero when it has none or the resolver could not say, since
// getnameinfo() then writes the address itself unless NI_NAMEREQD asks for a name.
int lookup_addr_dns(frg::span<char> name, frg::array<uint8_t, 16> &addr, int family) {
  const auto *files = resolver();
  if (!files || (family != AF_INET && family != AF_INET6)) {
    return 0;
  }

  int error = files->resolveAddress(family, addr.data(), name.data(), name.size());
  if (error == EAI_OVERFLOW) {
    return -EAI_OVERFLOW;
  }
  return error ? 0 : 1;
}

int lookup_name_hosts(struct lookup_result &, const char *, frg::string<MemoryAllocator> &, int) {
  return 0;
}

int lookup_addr_hosts(frg::span<char>, frg::array<uint8_t, 16> &, int) { return 0; }

int lookup_name_null(struct lookup_result &buf, int flags, int family) {
  if (flags & AI_PASSIVE) {
    if (family != AF_INET6) {
      struct dns_addr_buf addr_buf;
      addr_buf.family = AF_INET;

      in_addr_t addr = INADDR_ANY;
      memcpy(&addr_buf.addr, &addr, 4);

      buf.buf.push_back(addr_buf);
    }
    if (family != AF_INET) {
      struct dns_addr_buf addr_buf;
      addr_buf.family = AF_INET6;

      struct in6_addr addr = IN6ADDR_ANY_INIT;
      memcpy(&addr_buf.addr, &addr, 16);

      buf.buf.push_back(addr_buf);
    }
  } else {
    if (family != AF_INET6) {
      struct dns_addr_buf addr_buf;
      addr_buf.family = AF_INET;

      in_addr_t addr = htonl(INADDR_LOOPBACK);
      memcpy(&addr_buf.addr, &addr, 4);

      buf.buf.push_back(addr_buf);
    }
    if (family != AF_INET) {
      struct dns_addr_buf addr_buf;
      addr_buf.family = AF_INET6;

      struct in6_addr addr = IN6ADDR_LOOPBACK_INIT;
      memcpy(&addr_buf.addr, &addr, 16);

      buf.buf.push_back(addr_buf);
    }
  }
  return buf.buf.size();
}

int lookup_name_ip(struct lookup_result &buf, const char *name, int family) {
  if (family == AF_INET) {
    in_addr_t addr = 0;
    int res = inet_pton(AF_INET, name, &addr);

    if (res <= 0)
      return -EAI_NONAME;

    struct dns_addr_buf addr_buf;
    addr_buf.family = AF_INET;
    memcpy(&addr_buf.addr, &addr, 4);

    buf.buf.push_back(addr_buf);
    return 1;
  }

  if (family == AF_INET6) {
    struct in6_addr addr{};
    int res = inet_pton(AF_INET6, name, &addr);

    if (res <= 0)
      return -EAI_NONAME;

    struct dns_addr_buf addr_buf;
    addr_buf.family = AF_INET6;
    memcpy(&addr_buf.addr, &addr, 16);

    buf.buf.push_back(addr_buf);
    return 1;
  }

  // If no family was specified we try ipv4 and then ipv6.
  in_addr_t addr4 = 0;
  int res = inet_pton(AF_INET, name, &addr4);

  if (res > 0) {
    struct dns_addr_buf addr_buf;
    addr_buf.family = AF_INET;
    memcpy(&addr_buf.addr, &addr4, 4);

    buf.buf.push_back(addr_buf);
    return 1;
  }

  struct in6_addr addr6{};
  res = inet_pton(AF_INET6, name, &addr6);

  if (res <= 0)
    return -EAI_NONAME;

  struct dns_addr_buf addr_buf;
  addr_buf.family = AF_INET6;
  memcpy(&addr_buf.addr, &addr6, 16);

  buf.buf.push_back(addr_buf);
  return 1;
}
} // namespace mlibc
