/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interface addresses
 *   Desktop Base Library
 **********************************************************/
#include <base/files.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdlib.h>
#include <string.h>

// getifaddrs() from the network service's configuration (services/network.md): one entry for each
// IPv4 and IPv6 address of each interface, named as the service names it, "loopback" or the device
// it is bound to, such as "ethernet/0". An interface with no address has no entry, since there is
// no link-layer address family here to give it one. Flags are IFF_UP and IFF_RUNNING while its link
// is up, and IFF_LOOPBACK for loopback's. There are no broadcast or destination addresses, and
// ifa_data is null.
//
// A program needs `network` in its declaration (library/loader.md#declared-use), as for sockets;
// one without it fails with ENETDOWN.
namespace {
// An entry and everything it points to, freed at once.
struct Entry {
  ifaddrs entry;
  sockaddr_storage address;
  sockaddr_storage netmask;
  char name[];
};

struct Building {
  ifaddrs *first = nullptr;
  ifaddrs **next = &first;
  bool failed = false;
};

void fill(sockaddr_storage &into, int family, const uint8_t *bytes, size_t length) {
  memset(&into, 0, sizeof(into));
  if (family == AF_INET) {
    auto &ipv4 = reinterpret_cast<sockaddr_in &>(into);
    ipv4.sin_family = AF_INET;
    memcpy(&ipv4.sin_addr, bytes, length);
  } else {
    auto &ipv6 = reinterpret_cast<sockaddr_in6 &>(into);
    ipv6.sin6_family = AF_INET6;
    memcpy(&ipv6.sin6_addr, bytes, length);
  }
}

void found(void *context, const char *name, bool up, bool loopback, int family,
           const uint8_t *address, uint8_t prefixLength) {
  auto &building = *static_cast<Building *>(context);
  if (building.failed) {
    return;
  }

  auto nameLength = strlen(name);
  auto *entry = static_cast<Entry *>(calloc(1, sizeof(Entry) + nameLength + 1));
  if (!entry) {
    building.failed = true;
    return;
  }

  size_t length = family == AF_INET ? 4 : 16;
  uint8_t mask[16] = {};
  for (size_t bit = 0; bit < prefixLength && bit < length * 8; ++bit) {
    mask[bit / 8] |= static_cast<uint8_t>(0x80 >> (bit % 8));
  }
  fill(entry->address, family, address, length);
  fill(entry->netmask, family, mask, length);
  memcpy(entry->name, name, nameLength + 1);

  entry->entry.ifa_name = entry->name;
  entry->entry.ifa_flags = (up ? IFF_UP | IFF_RUNNING : 0) | (loopback ? IFF_LOOPBACK : 0);
  entry->entry.ifa_addr = reinterpret_cast<sockaddr *>(&entry->address);
  entry->entry.ifa_netmask = reinterpret_cast<sockaddr *>(&entry->netmask);
  *building.next = &entry->entry;
  building.next = &entry->entry.ifa_next;
}
} // namespace

extern "C" int getifaddrs(struct ifaddrs **list) {
  const auto *files = desktop::base::fileOperations();
  if (!files || !files->interfaceAddresses) {
    errno = ENOSYS;
    return -1;
  }

  Building building;
  int error = files->interfaceAddresses(found, &building);
  if (!error && building.failed) {
    error = ENOMEM;
  }
  if (error) {
    freeifaddrs(building.first);
    errno = error;
    return -1;
  }

  *list = building.first;
  return 0;
}

// Each entry is the start of its own allocation, an Entry, whose first member it is.
extern "C" void freeifaddrs(struct ifaddrs *list) {
  while (list) {
    auto *next = list->ifa_next;
    free(list);
    list = next;
  }
}
