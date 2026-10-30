/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Host name lookups
 *   Desktop C++ Base Library
 **********************************************************/
#include "sockets.h"

#include <arpa/inet.h>
#include <base/registry.h>
#include <netdb.h>
#include <string.h>

// The C library's lookups, which the network service's resolver answers. Each call opens its own
// connection on an executor of its own, on the calling thread: a lookup can wait seconds for a DNS
// server, and must hold neither the descriptor table's lock nor another thread's lookup back. See
// services/network.md#name-resolution.
namespace desktop::files {
namespace {
// Runs `call` against a fresh connection to the network service. `unreachable` is the result when
// the service cannot be opened.
template <typename Call> int withNetwork(int unreachable, Call call) {
  base::Executor executor;
  if (!executor.valid()) {
    return unreachable;
  }

  int result = unreachable;
  auto run = [&]() -> base::Task {
    auto opened = co_await base::openService(executor, "network");
    if (opened.ok()) {
      base::rpc::Client transport(executor, opened.handles.service.take(),
                                  rpc::Network::kInterfaceId);
      rpc::Network::Client network(transport);
      transport.start();
      result = co_await call(network);
      transport.stop();
    }
    executor.stop();
  };

  executor.spawn(run());
  executor.run();
  executor.drain();
  return result;
}

// The EAI_ value for a resolver failure.
int lookupError(SystemCallError status) {
  switch (status) {
  case SystemCallError::kNotFound:
  case SystemCallError::kInvalid:
    return EAI_NONAME;
  case SystemCallError::kNoMemory:
    return EAI_MEMORY;
  // The program may not reach the internet, so may not ask DNS servers: services/network.md#reach.
  case SystemCallError::kAccessDenied:
    return EAI_FAIL;
  default:
    return EAI_AGAIN;
  }
}
} // namespace

int resolveName(const char *name, int family,
                void (*found)(void *context, int family, const uint8_t *address), void *context,
                char *canonical, size_t capacity) {
  if (family != AF_UNSPEC && family != AF_INET && family != AF_INET6) {
    return EAI_FAMILY;
  }

  return withNetwork(EAI_AGAIN, [&](rpc::Network::Client &network) -> base::Async<int> {
    auto request = network.resolveRequest();
    request.setName(name);
    request.setIpv4(family != AF_INET6);
    request.setIpv6(family != AF_INET);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      co_return lookupError(answered.status());
    }

    auto results = answered.results();
    for (auto address : results.getAddresses()) {
      if (address.isIpv4() && address.getIpv4().size() == 4) {
        found(context, AF_INET, address.getIpv4().begin());
      } else if (address.isIpv6() && address.getIpv6().size() == 16) {
        found(context, AF_INET6, address.getIpv6().begin());
      }
    }

    if (capacity) {
      strlcpy(canonical, results.getCanonicalName().cStr(), capacity);
    }
    co_return 0;
  });
}

int resolveAddress(int family, const uint8_t *address, char *name, size_t capacity) {
  if (family != AF_INET && family != AF_INET6) {
    return EAI_FAMILY;
  }

  return withNetwork(EAI_AGAIN, [&](rpc::Network::Client &network) -> base::Async<int> {
    auto request = network.resolveAddressRequest();
    if (family == AF_INET6) {
      memcpy(request.initAddress().initIpv6(16).begin(), address, 16);
    } else {
      memcpy(request.initAddress().initIpv4(4).begin(), address, 4);
    }

    auto answered = co_await request.send();
    if (!answered.ok()) {
      co_return lookupError(answered.status());
    }

    auto found = answered.results().getName();
    if (found.size() >= capacity) {
      co_return EAI_OVERFLOW;
    }
    memcpy(name, found.cStr(), found.size() + 1);
    co_return 0;
  });
}

int addressesConfigured(bool *ipv4, bool *ipv6) {
  *ipv4 = false;
  *ipv6 = false;
  return withNetwork(ENETDOWN, [&](rpc::Network::Client &network) -> base::Async<int> {
    auto answered = co_await network.configurationRequest().send();
    if (!answered.ok()) {
      co_return ENETDOWN;
    }

    for (auto interface : answered.results().getInterfaces()) {
      for (auto assigned : interface.getAddresses()) {
        auto origin = assigned.getOrigin();
        if (origin == ::Network::Origin::LOOPBACK) {
          continue;
        }
        auto address = assigned.getAddress();
        if (address.isIpv4()) {
          *ipv4 = true;
        } else if (origin != ::Network::Origin::LINK_LOCAL) {
          *ipv6 = true;
        }
      }
    }
    co_return 0;
  });
}

int interfaceAddresses(void (*found)(void *context, const char *name, bool up, bool loopback,
                                     int family, const uint8_t *address, uint8_t prefixLength),
                       void *context) {
  return withNetwork(ENETDOWN, [&](rpc::Network::Client &network) -> base::Async<int> {
    auto answered = co_await network.configurationRequest().send();
    if (!answered.ok()) {
      co_return ENETDOWN;
    }

    for (auto interface : answered.results().getInterfaces()) {
      auto up = interface.getLink() == ::Network::Link::UP;
      auto name = interface.getName();
      for (auto assigned : interface.getAddresses()) {
        auto loopback = assigned.getOrigin() == ::Network::Origin::LOOPBACK;
        auto address = assigned.getAddress();
        if (address.isIpv4() && address.getIpv4().size() == 4) {
          found(context, name.cStr(), up, loopback, AF_INET, address.getIpv4().begin(),
                assigned.getPrefixLength());
        } else if (address.isIpv6() && address.getIpv6().size() == 16) {
          found(context, name.cStr(), up, loopback, AF_INET6, address.getIpv6().begin(),
                assigned.getPrefixLength());
        }
      }
    }
    co_return 0;
  });
}

int interfaces(void (*found)(void *context, const char *name, unsigned index), void *context) {
  return withNetwork(ENETDOWN, [&](rpc::Network::Client &network) -> base::Async<int> {
    auto answered = co_await network.configurationRequest().send();
    if (!answered.ok()) {
      co_return ENETDOWN;
    }

    for (auto interface : answered.results().getInterfaces()) {
      found(context, interface.getName().cStr(), interface.getIndex());
    }
    co_return 0;
  });
}
} // namespace desktop::files
