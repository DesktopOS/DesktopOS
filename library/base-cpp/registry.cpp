/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Service registry connections
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/message.h>
#include <base/system/object.h>
#include <base/trace.h>
#include <capnp/message.h>
#include <exception>
#include <service_registry.capnp.h>

namespace desktop::base {

Channel connectRegistry() {
  auto bootstrap = bootstrapChannel();
  if (!bootstrap.isValid()) {
    return {};
  }

  ChannelPair pair;
  try {
    pair = Channel::create();
  } catch (const std::exception &) {
    return {};
  }

  capnp::MallocMessageBuilder builder;
  ::desktop::rpc::ServiceRegistry::ConnectParamsHandles carried;
  carried.registry = std::move(pair.second);

  Handle handles[::desktop::rpc::ServiceRegistry::ConnectParamsHandles::kCount];
  size_t count = 0;
  carried.put(builder.initRoot<::ServiceRegistry::ConnectParams>(), handles, count);

  rpc::MessageHeader header = {};
  header.magic = rpc::kMagic;
  header.interfaceId = ::desktop::rpc::ServiceRegistry::kInterfaceId;
  header.flow = traceFlow();
  header.ordinal = static_cast<uint16_t>(::desktop::rpc::ServiceRegistry::Method::kConnect);
  header.kind = rpc::MessageKind::kOneWay;
  header.flags = rpc::MessageFlags::kNone;

  // The far end moves only if the write succeeds; otherwise `carried` still owns it and closes it.
  if (rpc::send(bootstrap, header, builder, handles, count) != SystemCallError::kSuccess) {
    return {};
  }

  carried.release();
  return std::move(pair.first);
}

Async<::desktop::rpc::ServiceRegistry::OpenResponse> openService(Executor &executor,
                                                                 const char *name) {
  return openService(executor, name, "");
}

Async<::desktop::rpc::ServiceRegistry::OpenResponse>
openService(Executor &executor, const char *name, const char *facet) {
  using ::desktop::rpc::ServiceRegistry;

  auto channel = connectRegistry();
  if (!channel.valid()) {
    co_return ServiceRegistry::makeOpenResponse(
        rpc::Client::Result(rpc::Message(), SystemCallError::kNoCall));
  }

  rpc::Client transport(executor, std::move(channel), ServiceRegistry::kInterfaceId);
  ServiceRegistry::Client registry(transport);
  transport.start();

  auto request = registry.openRequest();
  request.setName(name);
  request.setFacet(facet);

  auto opened = co_await request.send();
  transport.stop();
  co_return opened;
}
::desktop::rpc::ServiceRegistry::OpenResponse openService(const char *name) {
  return openService(name, "");
}

::desktop::rpc::ServiceRegistry::OpenResponse openService(const char *name, const char *facet) {
  return openService(name, facet, false);
}

::desktop::rpc::ServiceRegistry::OpenResponse openService(const char *name, const char *facet,
                                                          bool optional) {
  using ::desktop::rpc::ServiceRegistry;

  auto channel = connectRegistry();
  if (!channel.valid()) {
    return ServiceRegistry::makeOpenResponse(
        rpc::Client::Result(rpc::Message(), SystemCallError::kNoCall));
  }

  rpc::Client transport(std::move(channel), ServiceRegistry::kInterfaceId);
  ServiceRegistry::Client registry(transport);
  auto request = registry.openRequest();
  request.setName(name);
  request.setFacet(facet);
  request.setOptional(optional);
  return request.send().wait();
}

bool connectionLost(const rpc::Client &transport) {
  if (transport.finished()) {
    return true;
  }

  uint32_t signals = 0;
  return (objectSignals(transport.channel(), &signals) == SystemCallError::kSuccess) &&
         (signals & kSignalPeerClosed);
}
} // namespace desktop::base
