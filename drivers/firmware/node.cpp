/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the devicetree says of a PCI function
 *   Desktop Drivers
 **********************************************************/
#include "node.h"

#include <algorithm>
#include <base/rpc/client.h>
#include <devicetree.rpc.h>

namespace desktop::drivers {
base::Async<std::optional<Properties>> readNode(base::Executor &executor,
                                                rpc::PciFunction::Client &function,
                                                std::vector<std::string> names) {
  auto opened = co_await function.nodeRequest().send();
  if (!opened.ok()) {
    co_return std::nullopt;
  }
  base::rpc::Client transport(executor, opened.handles.node.take(),
                              rpc::DevicetreeNode::kInterfaceId);
  rpc::DevicetreeNode::Client node(transport);
  transport.start();
  Properties properties;
  for (const auto &name : names) {
    auto request = node.propertyRequest();
    request.setName(name.c_str());
    auto found = co_await request.send();
    if (found.ok() && found.results().getPresent()) {
      auto value = found.results().getValue();
      properties[name].assign(value.begin(), value.end());
    }
  }
  transport.stop();
  co_return properties;
}

std::string textOf(const Properties &properties, const char *name) {
  auto found = properties.find(name);
  if (found == properties.end()) {
    return {};
  }
  const auto &value = found->second;
  return {value.begin(), std::find(value.begin(), value.end(), 0)};
}
} // namespace desktop::drivers
