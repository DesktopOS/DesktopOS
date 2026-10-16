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

// openService on this thread, with a blocking client, for a caller with no executor.
Export::desktop::rpc::ServiceRegistry::OpenResponse openService(const char *name);
} // namespace desktop::base
