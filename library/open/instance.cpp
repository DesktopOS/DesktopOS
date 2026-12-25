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
#include <mutex>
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
  built.setRestore(opening.restore.c_str());
  auto asleep = built.initAsleep(static_cast<unsigned>(opening.asleep.size()));
  for (unsigned index = 0; index < asleep.size(); ++index) {
    asleep.set(index, opening.asleep[index].c_str());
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
  opening.restore = given.getRestore().cStr();
  for (auto id : given.getAsleep()) {
    opening.asleep.emplace_back(id.cStr());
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

namespace {
// Claims the instance, opening the Open service optionally for a process that may not declare it,
// as joining from the window library does for every program.
Claim claim(const Opening &opening, bool rejoin, bool optional) {
  auto opened = base::openService("open", "", optional);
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
} // namespace

Claim claimInstance(const Opening &opening, bool rejoin) { return claim(opening, rejoin, false); }

namespace {

// This process's part in its application's instance, which takeIntent, join, follow and Instance
// share, so the process joins once whoever asks first. Never destroyed, since a follower may still
// refer to it as the process ends.
struct Process {
  std::mutex mutex;

  // Whether the channel the Open service started the process with has been looked for, the opening
  // it held, and whether that has been given to the program.
  bool started = false;
  std::optional<Opening> first;
  bool firstGiven = false;

  // What joining found, once it has, and whether the process stands alone.
  bool joined = false;
  bool alone = false;
  Joined result;

  // The instance's openings, the handler they go to, and whether a follower reads them or the
  // program has left.
  base::Channel openings;
  std::function<void(Opening)> handler;
  bool following = false;
  bool left = false;
};

Process &process() {
  static auto *state = new Process;
  return *state;
}

// Takes the channel the Open service started the process with, the first time, holding the mutex.
// The service keeps the other end only for a single instance, whose later openings arrive on it, so
// then the process has joined as the instance; otherwise the channel held the intent alone.
void takeStarted(Process &state) {
  if (state.started) {
    return;
  }
  state.started = true;
  base::Channel channel(
      ChannelHandle(static_cast<uint64_t>(base::takeStartupHandle(base::kIntentStartupHandle))));
  if (!channel.valid()) {
    return;
  }
  auto status = SystemCallError::kSuccess;
  state.first = readOpening(channel, status);
  if (!state.first) {
    base::logWarning("The intent this program was opened with could not be read: %ld.",
                     static_cast<long>(status));
  }
  if (channel.peerId() != 0) {
    state.openings = std::move(channel);
    state.joined = true;
    state.result = {};
  }
}

// Claims the instance again on the executor, delivering nothing, after the Open service started
// again.
base::Async<Claim> rejoin(base::Executor &executor) {
  auto opened = co_await base::openService(executor, "open");
  if (!opened.ok()) {
    co_return Claim{.status = opened.status()};
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  transport.start();
  auto request = broker.claimRequest();
  request.initOpening();
  request.setRejoin(true);
  auto answer = co_await request.send();
  transport.stop();
  co_return claimed(answer);
}

// Gives each opening to the handler of the moment, called without the mutex held, so a handler may
// leave or set another.
base::Task followOpenings(base::Executor &executor) {
  auto &state = process();
  std::optional<Opening> first;
  std::function<void(Opening)> handler;
  {
    std::lock_guard lock(state.mutex);
    if (state.first && !state.firstGiven && !state.first->empty()) {
      first = *state.first;
    }
    state.firstGiven = true;
    handler = state.handler;
  }
  if (first && handler) {
    handler(std::move(*first));
  }

  for (;;) {
    auto status = SystemCallError::kSuccess;
    std::optional<Opening> opening;
    ChannelHandle openings;
    {
      std::lock_guard lock(state.mutex);
      if (state.left || !state.openings.valid()) {
        break;
      }
      opening = readOpening(state.openings, status);
      handler = state.handler;
      openings = state.openings.handle();
    }
    if (opening) {
      if (handler) {
        handler(std::move(*opening));
      }
      continue;
    }
    if (status == SystemCallError::kNotReady) {
      // Leaving closes the channel, which ends the wait.
      if (co_await base::Awaitable(executor, openings) != SystemCallError::kSuccess) {
        break;
      }
      continue;
    }
    if (status != SystemCallError::kPeerClosed) {
      base::logWarning("The application's openings could not be read: %ld.",
                       static_cast<long>(status));
      break;
    }
    auto claim = co_await rejoin(executor);
    std::lock_guard lock(state.mutex);
    if (state.left) {
      break;
    }
    if ((claim.status != SystemCallError::kSuccess) || claim.delivered) {
      base::logWarning("The application's instance could not be claimed again after the Open "
                       "service started again: %ld.",
                       static_cast<long>(claim.status));
      state.openings = base::Channel();
      break;
    }
    state.openings = std::move(claim.openings);
  }
  std::lock_guard lock(state.mutex);
  state.following = false;
}
} // namespace

std::optional<Intent> takeIntent() {
  auto &state = process();
  std::lock_guard lock(state.mutex);
  takeStarted(state);
  if (!state.first || state.firstGiven) {
    return std::nullopt;
  }
  state.firstGiven = true;
  return state.first->intent;
}

std::string restoring() {
  auto &state = process();
  std::lock_guard lock(state.mutex);
  takeStarted(state);
  return state.first ? state.first->restore : std::string();
}

Joined join(const Opening &forwarded) {
  auto &state = process();
  std::lock_guard lock(state.mutex);
  takeStarted(state);
  if (state.joined) {
    return state.result;
  }
  if (state.alone) {
    return {.status = SystemCallError::kInvalid};
  }
  auto claimed = claim(forwarded, false, true);
  state.joined = true;
  if (claimed.status == SystemCallError::kExists) {
    // It holds the instance already, through a channel it reads itself.
    state.result = {};
  } else {
    state.result = {.status = claimed.status, .delivered = claimed.delivered};
    if ((claimed.status == SystemCallError::kSuccess) && !claimed.delivered) {
      state.openings = std::move(claimed.openings);
    }
  }
  if ((state.result.status != SystemCallError::kSuccess) &&
      (state.result.status != SystemCallError::kInvalid)) {
    base::logDebug("This program runs without its application's instance: %ld.",
                   static_cast<long>(state.result.status));
  }
  return state.result;
}

void standAlone() {
  auto &state = process();
  std::lock_guard lock(state.mutex);
  if (!state.joined) {
    state.alone = true;
  }
}

bool follow(base::Executor &executor, std::function<void(Opening)> handler, bool replace) {
  auto &state = process();
  {
    std::lock_guard lock(state.mutex);
    if (handler && (replace || !state.handler)) {
      state.handler = std::move(handler);
    }
    if (state.following) {
      return !state.left;
    }
    if (state.left || !state.openings.valid()) {
      return false;
    }
    state.following = true;
  }
  executor.spawn(followOpenings(executor));
  return true;
}

void leave() {
  auto &state = process();
  std::lock_guard lock(state.mutex);
  state.left = true;
  state.openings = base::Channel();
  state.handler = nullptr;
}

Instance::Instance(base::Executor &executor, const Opening &forwarded) : executor_(executor) {
  auto joined = join(forwarded);
  delivered_ = joined.delivered;
  if ((joined.status != SystemCallError::kSuccess) &&
      (joined.status != SystemCallError::kInvalid)) {
    base::logWarning("This program runs without claiming its application's instance: %ld.",
                     static_cast<long>(joined.status));
  }
  auto &state = process();
  std::lock_guard lock(state.mutex);
  if (state.first) {
    first_ = *state.first;
  }
  state.firstGiven = true;
}

Instance::~Instance() { stop(); }

bool Instance::running() const {
  auto &state = process();
  std::lock_guard lock(state.mutex);
  return state.openings.valid() && !state.left;
}

void Instance::start(std::function<void(Opening)> opened) { follow(executor_, std::move(opened)); }

void Instance::stop() { leave(); }
} // namespace desktop::open
