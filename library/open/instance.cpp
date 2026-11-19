/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Single instances
 *   Desktop Open Library
 **********************************************************/
#include <open/instance.h>

#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <exception>
#include <open.capnp.h>
#include <open.rpc.h>
#include <utility>

namespace desktop::open {
namespace {

// The largest message a channel carries, which bounds an opening.
constexpr size_t kMaximumMessage = 65536;

void fill(::Opening::Builder built, const Opening &opening) {
  auto intent = built.initIntent();
  intent.setUrl(opening.intent.url.c_str());
  intent.setType(opening.intent.type.c_str());
  auto files = intent.initFiles(static_cast<unsigned>(opening.intent.files.size()));
  for (unsigned index = 0; index < files.size(); ++index) {
    const auto &file = opening.intent.files[index];
    files[index].setPath(file.path.c_str());
    files[index].setWrite(file.write);
    files[index].setLine(file.line);
    files[index].setColumn(file.column);
  }
  auto arguments = built.initArguments(static_cast<unsigned>(opening.arguments.size()));
  for (unsigned index = 0; index < arguments.size(); ++index) {
    arguments.set(index, opening.arguments[index].c_str());
  }
}

Opening parse(::Opening::Reader given) {
  Opening opening;
  auto intent = given.getIntent();
  opening.intent.url = intent.getUrl().cStr();
  opening.intent.type = intent.getType().cStr();
  for (auto file : intent.getFiles()) {
    opening.intent.files.push_back(
        {file.getPath().cStr(), file.getWrite(), file.getLine(), file.getColumn()});
  }
  for (auto argument : given.getArguments()) {
    opening.arguments.emplace_back(argument.cStr());
  }
  return opening;
}

// What Open.claim answered, as a Claim.
template <typename Response> Claim claimed(Response &answer) {
  Claim claim;
  claim.status = answer.status();
  if (answer.ok()) {
    claim.delivered = answer.results().getDelivered();
    if (!claim.delivered) {
      claim.openings = answer.handles.openings.take();
    }
  }
  return claim;
}
} // namespace

SystemCallError writeOpening(base::ChannelRef channel, const Opening &opening) {
  try {
    capnp::MallocMessageBuilder builder;
    fill(builder.initRoot<::Opening>(), opening);
    auto flat = capnp::messageToFlatArray(builder);
    auto bytes = flat.size() * sizeof(capnp::word);
    if (bytes > kMaximumMessage) {
      return SystemCallError::kInvalid;
    }
    return base::channelWrite(channel.handle(), flat.begin(), bytes, nullptr, 0);
  } catch (const std::exception &thrown) {
    base::logWarning("An opening could not be written: %s.", thrown.what());
    return SystemCallError::kNoMemory;
  }
}

std::optional<Opening> readOpening(base::ChannelRef channel, SystemCallError &status) {
  std::vector<capnp::word> words(kMaximumMessage / sizeof(capnp::word));
  auto size = words.size() * sizeof(capnp::word);
  size_t handles = 0;
  status = base::channelRead(channel.handle(), words.data(), &size, nullptr, &handles);
  if (status != SystemCallError::kSuccess) {
    return std::nullopt;
  }
  try {
    capnp::FlatArrayMessageReader reader(kj::arrayPtr(words.data(), size / sizeof(capnp::word)));
    return parse(reader.getRoot<::Opening>());
  } catch (const std::exception &thrown) {
    base::logWarning("An opening could not be read: %s.", thrown.what());
    status = SystemCallError::kBadFormat;
    return std::nullopt;
  }
}

Claim claimInstance(const Opening &opening, bool rejoin) {
  auto opened = base::openService("open");
  if (!opened.ok()) {
    return {.status = opened.status()};
  }
  try {
    base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    auto request = broker.claimRequest();
    fill(request.initOpening(), opening);
    request.setRejoin(rejoin);
    auto answer = request.send().wait();
    return claimed(answer);
  } catch (const std::exception &thrown) {
    base::logWarning("The application's instance could not be claimed: %s.", thrown.what());
    return {.status = base::errorOf(thrown)};
  }
}

struct Instance::State {
  explicit State(base::Executor &executor) : executor(executor) {}

  base::Executor &executor;
  base::Channel openings;
  std::function<void(Opening)> opened;
  bool stopped = false;

  // Claims the instance again on the executor, after the Open service started again.
  base::Async<bool> rejoin() {
    auto opened = co_await base::openService(executor, "open");
    if (!opened.ok() || stopped) {
      co_return false;
    }
    base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.claimRequest();
    request.initOpening();
    request.setRejoin(true);
    auto answer = co_await request.send();
    transport.stop();
    auto claim = claimed(answer);
    if (stopped || (claim.status != SystemCallError::kSuccess) || claim.delivered) {
      if (!stopped) {
        base::logWarning("The application's instance could not be claimed again after the Open "
                         "service started again: %ld.",
                         static_cast<long>(claim.status));
      }
      co_return false;
    }
    openings = std::move(claim.openings);
    co_return true;
  }

  static base::Task follow(std::shared_ptr<State> state) {
    while (!state->stopped) {
      auto status = SystemCallError::kSuccess;
      while (auto opening = readOpening(state->openings, status)) {
        if (state->stopped) {
          co_return;
        }
        state->opened(std::move(*opening));
      }
      if (state->stopped) {
        co_return;
      }
      if (status == SystemCallError::kNotReady) {
        auto waited = co_await base::Awaitable(state->executor, state->openings.handle());
        if (waited != SystemCallError::kSuccess) {
          co_return;
        }
        continue;
      }
      if ((status == SystemCallError::kBadFormat) || !co_await state->rejoin()) {
        co_return;
      }
    }
  }
};

Instance::Instance(base::Executor &executor, const Opening &forwarded)
    : state_(std::make_shared<State>(executor)) {
  base::Channel started(
      ChannelHandle(static_cast<uint64_t>(base::takeStartupHandle(base::kIntentStartupHandle))));
  if (started.valid()) {
    auto status = SystemCallError::kSuccess;
    if (auto opening = readOpening(started, status)) {
      first_ = std::move(*opening);
    }
    state_->openings = std::move(started);
    return;
  }

  auto claim = claimInstance(forwarded);
  if (claim.status != SystemCallError::kSuccess) {
    // Not an installed application declaring a single instance, or the Open service could not
    // be reached: it runs on its own, as any program does.
    if (claim.status != SystemCallError::kInvalid) {
      base::logWarning("This program runs without claiming its application's instance: %ld.",
                       static_cast<long>(claim.status));
    }
    return;
  }
  delivered_ = claim.delivered;
  state_->openings = std::move(claim.openings);
}

Instance::~Instance() { stop(); }

bool Instance::running() const { return state_->openings.valid() && !state_->stopped; }

void Instance::start(std::function<void(Opening)> opened) {
  if (!running() || state_->opened) {
    return;
  }
  state_->opened = std::move(opened);
  state_->executor.spawn(State::follow(state_));
}

void Instance::stop() {
  state_->stopped = true;
  state_->openings = base::Channel();
}
} // namespace desktop::open
