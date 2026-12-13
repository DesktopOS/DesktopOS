/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Connections to Docker's socket
 *   Desktop Machines Service
 **********************************************************/
#include "docker.h"
#include <algorithm>
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <charconv>
#include <settings/json.h>
#include <settings/value.h>
#include <strings.h>

namespace desktop::machines::service {
namespace {

// The most a request's head may take, after which the connection's bytes are passed on unread, and
// the most of a request's body read before it is passed on, after which it is passed on unchecked.
constexpr size_t kMostHead = 64 << 10;
constexpr size_t kMostBody = 4 << 20;

// The most bytes a channel message carries.
constexpr size_t kMessage = 64 << 10;

bool sameText(std::string_view first, std::string_view second) {
  return (first.size() == second.size()) &&
         (strncasecmp(first.data(), second.data(), first.size()) == 0);
}

std::string_view trim(std::string_view text) {
  while (!text.empty() && ((text.front() == ' ') || (text.front() == '\t'))) {
    text.remove_prefix(1);
  }
  while (!text.empty() && ((text.back() == ' ') || (text.back() == '\t'))) {
    text.remove_suffix(1);
  }
  return text;
}

// Whether a comma-separated header value or mount option list holds `token`.
bool hasToken(std::string_view list, std::string_view token) {
  while (!list.empty()) {
    auto comma = list.find(',');
    if (sameText(trim(list.substr(0, comma)), token)) {
      return true;
    }
    if (comma == std::string_view::npos) {
      break;
    }
    list.remove_prefix(comma + 1);
  }
  return false;
}

// Whether a path in Linux names the host's files: the shared folders are at the same paths there,
// under /User and /Volumes, with /Home a link to /User/Home (services/machines.md#shared-folders).
bool isHostPath(std::string_view path) {
  if (path.empty() || (path.front() != '/')) {
    return false;
  }
  path.remove_prefix(1);
  auto first = path.substr(0, path.find('/'));
  return (first == "User") || (first == "Volumes") || (first == "Home");
}

// An object's member, its name matched as Docker's engine matches it, ignoring case.
const settings::Value *member(const settings::Value &object, std::string_view name) {
  if (!object.isObject()) {
    return nullptr;
  }
  for (const auto &[key, value] : object.asObject()) {
    if (sameText(key, name)) {
      return &value;
    }
  }
  return nullptr;
}

std::string_view text(const settings::Value *value) {
  return (value && value->isString()) ? std::string_view(value->asString()) : std::string_view();
}

// The device of a local volume's options that bind one, as `docker volume create --opt o=bind
// --opt device=...` makes.
void addLocalBind(const settings::Value *options, std::vector<std::string> &found) {
  if (!options || !hasToken(text(member(*options, "o")), "bind")) {
    return;
  }
  auto device = text(member(*options, "device"));
  if (isHostPath(device)) {
    found.emplace_back(device);
  }
}

std::string reasonFor(int status) {
  switch (status) {
  case 403:
    return "Forbidden";
  default:
    return "Internal Server Error";
  }
}

std::string messageFor(SystemCallError status) {
  switch (status) {
  case SystemCallError::kNotFound:
    return "Linux is not installed.";
  case SystemCallError::kNoCall:
    return "This computer cannot run virtual machines.";
  default:
    return "Linux could not start. The log says why.";
  }
}
} // namespace

DockerRelay::DockerRelay(base::Executor &executor, base::Channel client, Open open, Share share)
    : executor_(executor), client_(std::move(client)), open_(std::move(open)),
      share_(std::move(share)) {}

void DockerRelay::start() { executor_.spawn(fromClient(shared_from_this())); }

std::string_view DockerRelay::endpoint(std::string_view target) {
  target = target.substr(0, target.find('?'));
  // "/v1.51/containers/create": the version the client speaks.
  if (target.starts_with("/v") && (target.size() > 2) && (target[2] >= '0') && (target[2] <= '9')) {
    auto slash = target.find('/', 1);
    auto version = target.substr(2, slash - 2);
    if (std::ranges::all_of(version,
                            [](char c) { return ((c >= '0') && (c <= '9')) || (c == '.'); })) {
      target = (slash == std::string_view::npos) ? std::string_view("/") : target.substr(slash);
    }
  }
  return target;
}

std::vector<std::string> DockerRelay::boundPaths(std::string_view target, std::string_view body) {
  std::vector<std::string> found;
  auto path = endpoint(target);
  settings::Value value;
  settings::Diagnostic error;
  // The settings dialect, since Go writes the fields it has nothing for as null.
  if (!settings::parseSettingsJson(body, value, error) || !value.isObject()) {
    return found;
  }
  if (path == "/volumes/create") {
    addLocalBind(member(value, "DriverOpts"), found);
    return found;
  }
  if (path != "/containers/create") {
    return found;
  }
  const auto *host = member(value, "HostConfig");
  if (!host) {
    return found;
  }
  if (const auto *binds = member(*host, "Binds"); binds && binds->isArray()) {
    // "source:target[:options]", where a source that is not a path names a volume.
    for (const auto &bind : binds->asArray()) {
      auto each = text(&bind);
      auto source = each.substr(0, each.find(':'));
      if (isHostPath(source)) {
        found.emplace_back(source);
      }
    }
  }
  if (const auto *mounts = member(*host, "Mounts"); mounts && mounts->isArray()) {
    for (const auto &mount : mounts->asArray()) {
      auto type = text(member(mount, "Type"));
      if (sameText(type, "bind")) {
        auto source = text(member(mount, "Source"));
        if (isHostPath(source)) {
          found.emplace_back(source);
        }
      } else if (sameText(type, "volume")) {
        const auto *options = member(mount, "VolumeOptions");
        const auto *driver = options ? member(*options, "DriverConfig") : nullptr;
        addLocalBind(driver ? member(*driver, "Options") : nullptr, found);
      }
    }
  }
  return found;
}

base::Task DockerRelay::fromClient(std::shared_ptr<DockerRelay> self) {
  std::vector<char> buffer(kMessage);
  while (!ended_) {
    ChannelReceiveArguments arguments = {};
    arguments.bytes = buffer.data();
    arguments.size = buffer.size();
    arguments.mode = ChannelReadMode::kPartial;
    auto error = base::channelReceive(client_.handle(), &arguments);
    if (error == SystemCallError::kNotReady) {
      (void)co_await base::Awaitable(executor_, client_.handle());
      continue;
    }
    if (error != SystemCallError::kSuccess) {
      break;
    }
    if (!arguments.size) {
      // An empty message, which a partial read never takes: the program will send nothing more,
      // which the engine is told once it has the rest. The program's going is still waited for.
      size_t none = 0;
      size_t handles = 0;
      (void)base::channelRead(client_.handle(), nullptr, &none, nullptr, &handles);
      if (guest_.valid() && !co_await markGuest()) {
        break;
      }
      continue;
    }
    pending_.append(buffer.data(), arguments.size);
    if (!co_await take()) {
      break;
    }
  }
  end();
}

base::Task DockerRelay::fromGuest(std::shared_ptr<DockerRelay> self) {
  std::vector<char> buffer(kMessage);
  while (!ended_) {
    ChannelReceiveArguments arguments = {};
    arguments.bytes = buffer.data();
    arguments.size = buffer.size();
    arguments.mode = ChannelReadMode::kPartial;
    auto error = base::channelReceive(guest_.handle(), &arguments);
    if (error == SystemCallError::kNotReady) {
      (void)co_await base::Awaitable(executor_, guest_.handle());
      continue;
    }
    if (error != SystemCallError::kSuccess) {
      break;
    }
    if (!arguments.size) {
      size_t none = 0;
      size_t handles = 0;
      (void)base::channelRead(guest_.handle(), nullptr, &none, nullptr, &handles);
      if (!co_await markClient()) {
        break;
      }
      continue;
    }
    if (!co_await write(client_.handle(), std::string_view(buffer.data(), arguments.size))) {
      break;
    }
  }
  end();
}

base::Async<bool> DockerRelay::take() {
  for (;;) {
    if (ended_) {
      co_return false;
    }
    switch (state_) {
    case State::kPassing: {
      auto bytes = std::exchange(pending_, {});
      if (bytes.empty()) {
        co_return true;
      }
      co_return co_await toGuest(bytes);
    }

    case State::kHead: {
      auto end = pending_.find("\r\n\r\n");
      if (end == std::string::npos) {
        if (pending_.size() <= kMostHead) {
          co_return true;
        }
        state_ = State::kPassing;
        continue;
      }
      auto head = pending_.substr(0, end + 4);
      pending_.erase(0, end + 4);
      if (!co_await request(std::move(head), false)) {
        co_return false;
      }
      continue;
    }

    case State::kBody:
    case State::kChunkData: {
      if (remaining_) {
        if (pending_.empty()) {
          co_return true;
        }
        auto count = static_cast<size_t>(std::min<uint64_t>(remaining_, pending_.size()));
        auto part = pending_.substr(0, count);
        pending_.erase(0, count);
        remaining_ -= count;
        if (!co_await hold(part, part)) {
          co_return false;
        }
      }
      if (remaining_) {
        continue;
      }
      if (state_ == State::kChunkData) {
        state_ = State::kChunkEnd;
        continue;
      }
      if (!co_await request({}, true)) {
        co_return false;
      }
      continue;
    }

    case State::kChunkSize:
    case State::kChunkEnd:
    case State::kTrailers: {
      auto end = pending_.find("\r\n");
      if (end == std::string::npos) {
        if (pending_.size() <= kMostHead) {
          co_return true;
        }
        state_ = State::kPassing;
        continue;
      }
      auto line = pending_.substr(0, end + 2);
      pending_.erase(0, end + 2);
      if (!co_await hold(line, {})) {
        co_return false;
      }
      if (state_ == State::kChunkEnd) {
        state_ = State::kChunkSize;
        continue;
      }
      if (state_ == State::kTrailers) {
        // The empty line that ends the trailers ends the request.
        if ((end == 0) && !co_await request({}, true)) {
          co_return false;
        }
        continue;
      }
      // A chunk's size, in hexadecimal, before any extension; the last is 0.
      auto size = std::string_view(line).substr(0, line.find_first_of(";\r"));
      uint64_t count = 0;
      auto parsed = std::from_chars(size.data(), size.data() + size.size(), count, 16);
      if ((parsed.ec != std::errc()) || (parsed.ptr != size.data() + size.size())) {
        state_ = State::kPassing;
        continue;
      }
      remaining_ = count;
      state_ = count ? State::kChunkData : State::kTrailers;
      continue;
    }
    }
  }
}

base::Async<bool> DockerRelay::request(std::string head, bool whole) {
  if (!whole) {
    // The request line and the headers this reads.
    auto lineEnd = head.find("\r\n");
    std::string_view line(head.data(), lineEnd);
    auto space = line.find(' ');
    auto method = line.substr(0, space);
    auto rest = (space == std::string_view::npos) ? std::string_view() : line.substr(space + 1);
    target_ = std::string(rest.substr(0, rest.find(' ')));
    uint64_t length = 0;
    bool chunked = false;
    upgrading_ = false;
    std::string_view headers(head.data() + lineEnd + 2, head.size() - lineEnd - 2);
    while (!headers.empty()) {
      auto end = headers.find("\r\n");
      auto field = headers.substr(0, end);
      headers.remove_prefix((end == std::string_view::npos) ? headers.size() : end + 2);
      auto colon = field.find(':');
      if (colon == std::string_view::npos) {
        continue;
      }
      auto name = trim(field.substr(0, colon));
      auto value = trim(field.substr(colon + 1));
      if (sameText(name, "Content-Length")) {
        std::from_chars(value.data(), value.data() + value.size(), length);
      } else if (sameText(name, "Transfer-Encoding")) {
        chunked = hasToken(value, "chunked");
      } else if (sameText(name, "Upgrade")) {
        upgrading_ = true;
      }
    }

    // A request that creates a container or a volume is read whole first, for what it binds.
    auto path = endpoint(target_);
    holding_ = (method == "POST") &&
               ((path == "/containers/create") || (path == "/volumes/create")) &&
               (chunked || (length <= kMostBody));
    held_ = holding_ ? std::move(head) : std::string();
    decoded_.clear();
    if (!holding_ && !co_await toGuest(head)) {
      co_return false;
    }
    if (chunked) {
      state_ = State::kChunkSize;
      co_return true;
    }
    if (length) {
      state_ = State::kBody;
      remaining_ = length;
      co_return true;
    }
  }

  // The whole request has been read.
  state_ = upgrading_ ? State::kPassing : State::kHead;
  if (!holding_) {
    co_return true;
  }
  holding_ = false;
  auto request = std::exchange(held_, {});
  for (auto &path : boundPaths(target_, decoded_)) {
    auto shared = co_await share_(path);
    if (ended_) {
      co_return false;
    }
    if (!shared) {
      co_return co_await answer(403,
                                path + " is not shared with Linux. To share it, choose Ask Again "
                                       "for Linux in Settings, Privacy, and try again.",
                                false);
    }
  }
  co_return co_await toGuest(request);
}

base::Async<bool> DockerRelay::hold(std::string_view raw, std::string_view data) {
  if (!holding_) {
    co_return co_await toGuest(raw);
  }
  held_ += raw;
  decoded_ += data;
  if (decoded_.size() <= kMostBody) {
    co_return true;
  }
  holding_ = false;
  decoded_.clear();
  co_return co_await toGuest(std::exchange(held_, {}));
}

base::Async<bool> DockerRelay::toGuest(std::string_view bytes) {
  if (!opened_) {
    opened_ = true;
    // Kept: the bytes may be pending_'s, which the program's next message changes.
    std::string kept(bytes);
    auto [status, channel] = co_await open_();
    if (ended_) {
      co_return false;
    }
    if (status != SystemCallError::kSuccess) {
      (void)co_await answer(500, messageFor(status), true);
      co_return false;
    }
    guest_ = std::move(channel);
    executor_.spawn(fromGuest(shared_from_this()));
    co_return co_await write(guest_.handle(), kept);
  }
  if (!guest_.valid()) {
    co_return false;
  }
  co_return co_await write(guest_.handle(), bytes);
}

base::Async<bool> DockerRelay::markClient() { co_return co_await write(client_.handle(), {}); }

base::Async<bool> DockerRelay::markGuest() { co_return co_await write(guest_.handle(), {}); }

base::Async<bool> DockerRelay::answer(int status, const std::string &message, bool closing) {
  settings::Value body(settings::Value::Object{{"message", settings::Value(message)}});
  std::string json;
  settings::Diagnostic error;
  (void)settings::formatJson(body, json, error, false);
  json += '\n';
  auto response =
      "HTTP/1.1 " + std::to_string(status) + " " + reasonFor(status) +
      "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(json.size()) +
      (closing ? "\r\nConnection: close" : "") + "\r\n\r\n" + json;
  co_return co_await write(client_.handle(), response) && !closing;
}

// Writes `bytes`, as messages of at most kMessage, or an empty message for none, waiting for room.
base::Async<bool> DockerRelay::write(ChannelHandle channel, std::string_view bytes) {
  // Kept, since the caller's may change while this waits.
  std::string kept(bytes);
  size_t at = 0;
  do {
    auto count = std::min(kept.size() - at, kMessage);
    auto error = base::channelWrite(channel, kept.data() + at, count, nullptr, 0);
    if (error == SystemCallError::kNotReady) {
      (void)co_await base::Awaitable(executor_, channel, kSignalWritable | kSignalPeerClosed);
      if (ended_) {
        co_return false;
      }
      continue;
    }
    if (error != SystemCallError::kSuccess) {
      co_return false;
    }
    at += count;
  } while (at < kept.size());
  co_return true;
}

void DockerRelay::end() {
  if (ended_) {
    return;
  }
  // Each side's waits end as its channel closes, and each coroutine then stops.
  ended_ = true;
  client_ = base::Channel();
  guest_ = base::Channel();
}
} // namespace desktop::machines::service
