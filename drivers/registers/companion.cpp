/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The parts that serve a device alone
 *   Desktop Drivers
 **********************************************************/
#include "companion.h"

#include <cstring>

namespace desktop::drivers {
base::Async<std::optional<Companion>> companion(rpc::DevicetreeNode::Client &node,
                                                rpc::DeviceManager::Client &manager,
                                                const char *property) {
  auto request = node.companionRequest();
  request.setProperty(property);
  auto found = co_await request.send();
  if (!found.ok()) {
    co_return std::nullopt;
  }

  Companion parts;
  parts.node = found.handles.node.take();
  parts.registers = co_await window(manager, found.results().getRegion());
  if (!parts.registers.base()) {
    co_return std::nullopt;
  }
  if (found.results().getHasInterrupt()) {
    auto line = manager.interruptRequest();
    line.setIndex(found.results().getInterrupt());
    auto claimed = co_await line.send();
    if (!claimed.ok()) {
      co_return std::nullopt;
    }
    parts.interrupt = claimed.handles.interrupt.take();
  }
  co_return parts;
}

base::Async<std::optional<std::vector<uint32_t>>> cells(rpc::DevicetreeNode::Client &node,
                                                        const char *property) {
  auto request = node.propertyRequest();
  request.setName(property);
  auto answer = co_await request.send();
  if (!answer.ok() || !answer.results().getPresent()) {
    co_return std::nullopt;
  }
  std::vector<uint32_t> found;
  auto bytes = answer.results().getValue();
  for (size_t at = 0; at + sizeof(uint32_t) <= bytes.size(); at += sizeof(uint32_t)) {
    uint32_t cell = 0;
    std::memcpy(&cell, bytes.begin() + at, sizeof(cell));
    found.push_back(__builtin_bswap32(cell));
  }
  co_return found;
}
} // namespace desktop::drivers
