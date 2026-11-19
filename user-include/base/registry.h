/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Service registry connections
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <desktop/export.h>
#include <service_registry.rpc.h>

// Reaching services by name. Each caller gets its own registry channel, so callers on any executor
// or thread cannot read each other's replies; services/loader/service_registry.capnp explains why
// the bootstrap channel is never read.
namespace desktop::base {

// A new channel speaking ServiceRegistry for this process, served by the Loader until it is closed.
// Invalid when the process has no bootstrap channel, or the request could not be sent.
//
// For a caller that opens several names over time on one executor, which can keep one client on
// this. A single open is simpler with openService.
Export Channel connectRegistry();

// Opens `name` on a registry channel of its own, closed again once answered. Fails with kNoCall
// when no registry channel could be connected.
Export Async<::desktop::rpc::ServiceRegistry::OpenResponse> openService(Executor &executor,
                                                                        const char *name);

// The same, asking for the service's protocol `facet` (ServiceRegistry.open).
Export Async<::desktop::rpc::ServiceRegistry::OpenResponse>
openService(Executor &executor, const char *name, const char *facet);

// openService on this thread, with a blocking client, for a caller with no executor.
Export::desktop::rpc::ServiceRegistry::OpenResponse openService(const char *name);
Export::desktop::rpc::ServiceRegistry::OpenResponse openService(const char *name,
                                                                const char *facet);

// The same, for a library asking on its program's behalf without knowing whether the program
// declares `name` (`optional`, ServiceRegistry.open): the Loader then logs no refusal as the
// program's mistake.
Export::desktop::rpc::ServiceRegistry::OpenResponse openService(const char *name, const char *facet,
                                                                bool optional);

// Whether the far end of a connection a program keeps to a service has closed, as it does when the
// service ends. A program keeping one connection for its life asks this before using it, and opens
// the service again if so: the Loader starts a service that ended when it is next opened, unless it
// has given up on it, and then the open fails. See library/loader.md#when-a-service-ends.
//
// Read from the channel rather than waiting for the client to notice, since a blocking client has
// no reader and an executor's reader notices only when its executor next runs.
Export bool connectionLost(const rpc::Client &transport);
} // namespace desktop::base
