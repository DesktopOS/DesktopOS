/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   One connection from another computer
 *   SSH Server
 **********************************************************/
#include "connection.h"
#include "../../ports/openssh/server/verify.h"
#include "../keys/wire.h"
#include <algorithm>
#include <base/files.h>
#include <base/log.h>
#include <base/system/object.h>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <settings/sandbox.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace desktop::ssh {
namespace {
using Clock = std::chrono::steady_clock;

constexpr const char *kLogin = "SshLogin";
constexpr const char *kSession = "SshSession";

// How long a client has to log in, and again once the person is asked about its key, how long
// SshSession has to end once the client has gone, and how long the client has to take the last of
// what was written to it.
constexpr auto kLoginTime = std::chrono::minutes(2);
constexpr auto kEndTime = std::chrono::seconds(10);
constexpr auto kDrainTime = std::chrono::seconds(5);

// How long either program has to take a message.
constexpr int kSayMilliseconds = 10000;

// What each direction holds of the bytes passed on.
constexpr size_t kPassed = 128 * 1024;

// The most memory SshLogin may own.
constexpr uint64_t kLoginMemory = 64 * 1024 * 1024;

// The longest message SshLogin sends before a client has logged in, and the most it asks about keys
// and says for the log.
constexpr size_t kLongestQuestion = 256 * 1024;
constexpr unsigned kMostQuestions = 128;
constexpr unsigned kMostLines = 16;

// The most descriptors that come with one message, and what is kept of any sent without one.
constexpr size_t kMostPassed = 2;

// The longest command a client may have run, and the longest TERM and COLORTERM kept.
constexpr size_t kLongestCommand = 32 * 1024;
constexpr size_t kLongestType = 64;

// OpenSSH's level for an error, below which are worse ones.
constexpr uint32_t kErrorLevel = 2;

// Whether `data` is as long as the hash a key exchange comes to: SHA-1's, SHA-256's, SHA-384's or
// SHA-512's. This computer signs nothing else for a program that speaks to strangers.
bool isHash(std::span<const uint8_t> data) {
  return (data.size() == 20) || (data.size() == 32) || (data.size() == 48) || (data.size() == 64);
}

void discard(int &descriptor) {
  if (descriptor >= 0) {
    ::close(descriptor);
    descriptor = -1;
  }
}

int milliseconds(Clock::time_point deadline) {
  auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
  return static_cast<int>(std::clamp<int64_t>(left, 0, 60 * 1000));
}
} // namespace

Connection::Connection(Host &host, int client, const Address &peer, uint16_t peerPort,
                       const Address &local, uint16_t localPort, uint64_t session)
    : host_(host), client_(client), wake_(eventfd(0, EFD_NONBLOCK)), peer_(peer),
      peerPort_(peerPort), local_(local), localPort_(localPort), session_(session) {
  in_.buffer.resize(kPassed);
  out_.buffer.resize(kPassed);
}

Connection::~Connection() {
  discard(client_);
  discard(wake_);
}

void Connection::end() {
  ending_ = true;
  uint64_t one = 1;
  (void)!write(wake_, &one, sizeof(one));
}

void Connection::run() {
  int on = 1;
  (void)setsockopt(client_, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
  (void)setsockopt(client_, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
  if ((wake_ >= 0) && pause(host_.wait(peer_)) && startLogin()) {
    serve();
  }
  stopProgram();
  discard(relay_);
  discard(served_);
  discard(client_);

  // Whoever still waits for a terminal is told there is none.
  begun_ = false;
  offering_ = false;
  work();
  if (auto opened = std::exchange(opening_, nullptr)) {
    opened({});
  }
  host_.ended(*this);
}

void Connection::leave(std::function<void()> task) {
  {
    std::lock_guard held(tasksLock_);
    tasks_.push_back(std::move(task));
  }
  uint64_t one = 1;
  (void)!write(wake_, &one, sizeof(one));
}

void Connection::work() {
  std::vector<std::function<void()>> tasks;
  {
    std::lock_guard held(tasksLock_);
    tasks.swap(tasks_);
  }
  for (auto &task : tasks) {
    task();
  }
}

void Connection::openTerminal(std::function<void(SessionTerminal)> opened) {
  leave([this, opened = std::move(opened)]() mutable {
    if (!begun_) {
      opened({});
    } else if (opening_) {
      opened({.opened = SSH_IN_USE});
    } else {
      opening_ = std::move(opened);
      (void)say(SSH_MESSAGE_TERMINAL, {});
    }
  });
}

void Connection::started(uint32_t terminal, base::Process program) {
  auto shared = std::make_shared<base::Process>(std::move(program));
  leave([this, terminal, shared] {
    ObjectInfo about{};
    int descriptor = -1;
    if (!begun_ || (base::objectInfo(shared->handle(), &about) != SystemCallError::kSuccess) ||
        base::fileOperations()->wrapHandle(shared->release(), about.rights, &descriptor)) {
      return;
    }
    keys::Writer message;
    message.u32(terminal);
    (void)say(SSH_MESSAGE_PROGRAM, message.bytes, descriptor);
    ::close(descriptor);
  });
}

void Connection::finished(uint32_t terminal, int status, std::string text) {
  leave([this, terminal, status, text = std::move(text)] {
    if (begun_) {
      keys::Writer message;
      message.u32(terminal);
      message.u32(static_cast<uint32_t>(status));
      message.text(text);
      (void)say(SSH_MESSAGE_ENDED, message.bytes);
    }
  });
}

void Connection::decided(std::optional<AdmittedKey> key) {
  leave([this, key = std::move(key)] {
    if (std::exchange(offering_, false)) {
      loggedIn_ = key;
      (void)tell(key ? SSH_AGREED : SSH_REFUSED);
    }
  });
}

bool Connection::pause(std::chrono::seconds time) {
  if (time.count()) {
    base::logInfo("%s waits %lld s after failing to log in.", peer_.text().c_str(),
                  static_cast<long long>(time.count()));
  }
  auto until = Clock::now() + time;
  while (!ending_ && (Clock::now() < until)) {
    pollfd wake{wake_, POLLIN, 0};
    (void)poll(&wake, 1, milliseconds(until));
  }
  return !ending_;
}

bool Connection::startLogin() {
  int ends[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, ends)) {
    base::logWarning("A connection could not be served: %s.", strerror(errno));
    return false;
  }
  relay_ = ends[0];
  served_ = ends[1];
  (void)fcntl(relay_, F_SETFL, O_NONBLOCK);

  keys::Writer message;
  message.string(host_.key());
  message.text(peer_.text());
  message.u32(peerPort_);
  message.text(local_.text());
  message.u32(localPort_);

  // No service, no file and no network: only the two sockets it is given.
  base::SpawnRestriction nothing;
  nothing.view = true;
  nothing.memory = kLoginMemory;
  std::vector<std::string> none;
  return start(kLogin, {.restriction = &nothing, .environment = &none}, message.bytes);
}

bool Connection::startSession(std::span<const uint8_t> state) {
  // SshLogin is done with the connection, and ends before anything else reads from it.
  stopProgram();

  settings::sandbox::Profile profile;
  if (std::string error; !settings::sandbox::read(loggedIn_->profile, profile, error)) {
    base::logWarning("%s could not log in: %s.", loggedIn_->name.c_str(), error.c_str());
    return false;
  }

  keys::Writer message;
  message.string(host_.key());
  message.text(peer_.text());
  message.u32(peerPort_);
  message.text(local_.text());
  message.u32(localPort_);
  message.text(user_);
  message.string(state);

  auto pointers = [](const std::vector<std::string> &texts) {
    std::vector<const char *> list;
    for (const auto &text : texts) {
      list.push_back(text.c_str());
    }
    return list;
  };
  auto uses = pointers(profile.uses);
  std::vector<base::SpawnFileGrant> files;
  for (const auto &[path, write] : profile.files) {
    files.push_back({path.c_str(), write});
  }
  base::SpawnRestriction restriction;
  restriction.uses = uses.data();
  restriction.useCount = uses.size();
  restriction.jit = profile.jit;
  restriction.view = profile.view;
  restriction.files = files.data();
  restriction.fileCount = files.size();
  restriction.temporary = profile.temporary.empty() ? nullptr : profile.temporary.c_str();
  restriction.bounds = true;
  if (!start(kSession,
             {.restriction = profile.full ? nullptr : &restriction,
              .profile = true,
              .remote = session_,
              .environment = &host_.environment()},
             message.bytes)) {
    return false;
  }

  // The program's end is its own from here on, so the relay ends when it does.
  discard(served_);
  begun_ = true;
  host_.began(*this);
  return true;
}

bool Connection::start(const char *name, const Launch &launch, const Bytes &message) {
  int control[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, control)) {
    base::logWarning("A connection could not be served: %s.", strerror(errno));
    return false;
  }

  std::vector<const char *> environment;
  for (const auto &entry : *launch.environment) {
    environment.push_back(entry.c_str());
  }
  base::SpawnDescriptor descriptors[] = {{control[1], SSH_SERVER_DESCRIPTOR}};
  base::SpawnRequest request;
  request.name = name;
  request.arguments = &name;
  request.argumentCount = 1;
  request.environment = environment.data();
  request.environmentCount = environment.size();
  request.directory = "/";
  request.input = served_;
  request.descriptors = descriptors;
  request.descriptorCount = std::size(descriptors);
  request.restriction = launch.restriction;
  request.profile = launch.profile;
  request.remote = launch.remote;
  auto error = base::spawn(request, &program_.process);
  ::close(control[1]);
  if (error) {
    ::close(control[0]);
    program_.process = 0;
    base::logWarning("%s could not be started: %s.", name, strerror(error));
    return false;
  }
  program_.control = control[0];
  (void)fcntl(program_.control, F_SETFL, O_NONBLOCK);
  return say(SSH_MESSAGE_START, message);
}

void Connection::stopProgram() {
  discard(program_.control);
  heard_.clear();
  for (auto &descriptor : passed_) {
    discard(descriptor);
  }
  passed_.clear();
  if (!program_.process) {
    return;
  }
  (void)base::signalChild(program_.process, SIGKILL);
  uint64_t ended = 0;
  int status = 0;
  (void)base::waitFor(program_.process, true, &ended, &status);
  program_.process = 0;
}

bool Connection::take(int from, Passing &passing) {
  if (passing.end == passing.buffer.size()) {
    std::copy(passing.buffer.begin() + static_cast<ptrdiff_t>(passing.start),
              passing.buffer.begin() + static_cast<ptrdiff_t>(passing.end), passing.buffer.begin());
    passing.end -= passing.start;
    passing.start = 0;
  }
  auto count =
      recv(from, passing.buffer.data() + passing.end, passing.buffer.size() - passing.end, 0);
  if (count > 0) {
    passing.end += static_cast<size_t>(count);
    return true;
  }
  if ((count < 0) && ((errno == EAGAIN) || (errno == EINTR))) {
    return true;
  }
  passing.ended = true;
  return count == 0;
}

bool Connection::give(int to, Passing &passing) {
  auto count =
      send(to, passing.buffer.data() + passing.start, passing.end - passing.start, MSG_NOSIGNAL);
  if (count < 0) {
    return (errno == EAGAIN) || (errno == EINTR);
  }
  passing.start += static_cast<size_t>(count);
  if (passing.start == passing.end) {
    passing.start = passing.end = 0;
  }
  return true;
}

void Connection::serve() {
  auto deadline = Clock::now() + kLoginTime;
  auto limited = true;
  while (!ending_) {
    // One with nothing to wait for is left out, since its far end going would be reported for ever.
    auto wanted = [](int descriptor, bool read, bool write) {
      auto events = static_cast<short>((read ? POLLIN : 0) | (write ? POLLOUT : 0));
      return pollfd{events ? descriptor : -1, events, 0};
    };
    pollfd waits[] = {wanted(client_, in_.room(), out_.waiting()),
                      wanted(relay_, out_.room(), in_.waiting()),
                      wanted(program_.control, true, false), wanted(wake_, true, false)};
    if ((poll(waits, std::size(waits), limited ? milliseconds(deadline) : -1) < 0) &&
        (errno != EINTR)) {
      base::logWarning("A connection could not be waited for: %s.", strerror(errno));
      return;
    }

    constexpr short kReadable = POLLIN | POLLHUP | POLLERR;
    constexpr short kWritable = POLLOUT | POLLHUP | POLLERR;
    if ((waits[0].revents & kReadable) && in_.room() && !take(client_, in_)) {
      return;
    }
    if ((waits[1].revents & kWritable) && in_.waiting() && !give(relay_, in_)) {
      return;
    }
    if ((waits[1].revents & kReadable) && out_.room()) {
      (void)take(relay_, out_);
    }
    if ((waits[0].revents & kWritable) && out_.waiting() && !give(client_, out_)) {
      return;
    }

    if (waits[3].revents) {
      uint64_t count = 0;
      (void)!read(wake_, &count, sizeof(count));
      work();
    }

    // The client's end is passed on once all it sent is, and the program then has a moment to end.
    if (in_.ended && !in_.waiting() && !in_.told) {
      in_.told = true;
      (void)shutdown(relay_, SHUT_WR);
      deadline = Clock::now() + kEndTime;
      limited = true;
    }

    auto began = begun_;
    auto offering = offering_;
    if ((waits[2].revents & kReadable) && !hear()) {
      drain();
      return;
    }
    if (!began && begun_ && !in_.told) {
      limited = false;
    }
    if (offering_) {
      // Nothing is asked for a client that has gone.
      if (in_.ended) {
        return;
      }
      if (!offering) {
        deadline = Clock::now() + kLoginTime;
      }
    }
    if (limited && (Clock::now() >= deadline)) {
      if (!begun_) {
        base::logInfo("%s did not log in within %lld s.", peer_.text().c_str(),
                      static_cast<long long>(std::chrono::seconds(kLoginTime).count()));
      }
      return;
    }
  }
}

void Connection::drain() {
  auto deadline = Clock::now() + kDrainTime;
  while (!ending_ && (Clock::now() < deadline)) {
    while (out_.room()) {
      auto held = out_.end - out_.start;
      if (!take(relay_, out_) || (out_.end - out_.start == held)) {
        break;
      }
    }
    if (!out_.waiting()) {
      return;
    }
    pollfd waits[] = {{client_, POLLOUT, 0}, {wake_, POLLIN, 0}};
    (void)poll(waits, std::size(waits), milliseconds(deadline));
    if (waits[0].revents && !give(client_, out_)) {
      return;
    }
  }
}

bool Connection::say(uint8_t type, std::span<const uint8_t> content, int descriptor) {
  keys::Writer message;
  message.u32(static_cast<uint32_t>(content.size() + 1));
  message.byte(type);
  message.bytes.insert(message.bytes.end(), content.begin(), content.end());
  alignas(cmsghdr) uint8_t control[CMSG_SPACE(sizeof(int))] = {};
  for (size_t at = 0; at < message.bytes.size();) {
    iovec bytes{message.bytes.data() + at, message.bytes.size() - at};
    msghdr part{};
    part.msg_iov = &bytes;
    part.msg_iovlen = 1;
    if (!at && (descriptor >= 0)) {
      part.msg_control = control;
      part.msg_controllen = sizeof(control);
      auto *header = CMSG_FIRSTHDR(&part);
      header->cmsg_level = SOL_SOCKET;
      header->cmsg_type = SCM_RIGHTS;
      header->cmsg_len = CMSG_LEN(sizeof(int));
      std::memcpy(CMSG_DATA(header), &descriptor, sizeof(int));
    }
    auto count = sendmsg(program_.control, &part, MSG_NOSIGNAL);
    if (count >= 0) {
      at += static_cast<size_t>(count);
      continue;
    }
    pollfd room{program_.control, POLLOUT, 0};
    if ((errno != EAGAIN) || (poll(&room, 1, kSayMilliseconds) <= 0)) {
      return false;
    }
  }
  return true;
}

bool Connection::hear() {
  uint8_t bytes[16 * 1024];
  alignas(cmsghdr) uint8_t control[CMSG_SPACE(kMostPassed * sizeof(int))];
  iovec into{bytes, sizeof(bytes)};
  msghdr part{};
  part.msg_iov = &into;
  part.msg_iovlen = 1;
  part.msg_control = control;
  part.msg_controllen = sizeof(control);
  auto count = recvmsg(program_.control, &part, MSG_CMSG_CLOEXEC);
  if (count <= 0) {
    return (count < 0) && ((errno == EAGAIN) || (errno == EINTR));
  }
  for (auto *header = CMSG_FIRSTHDR(&part); header; header = CMSG_NXTHDR(&part, header)) {
    if ((header->cmsg_level == SOL_SOCKET) && (header->cmsg_type == SCM_RIGHTS)) {
      for (size_t at = 0; at + sizeof(int) <= header->cmsg_len - CMSG_LEN(0); at += sizeof(int)) {
        int descriptor = -1;
        std::memcpy(&descriptor, CMSG_DATA(header) + at, sizeof(int));
        passed_.push_back(descriptor);
      }
    }
  }
  // Only a session has any to pass, with a message that takes them.
  if (!passed_.empty() && (!begun_ || (passed_.size() > kMostPassed))) {
    base::logWarning("A connection's program sent descriptors it was not asked for.");
    return false;
  }
  heard_.insert(heard_.end(), bytes, bytes + count);

  auto longest = loggedIn_ ? size_t{SSH_LONGEST_MESSAGE} : kLongestQuestion;
  while (heard_.size() >= 4) {
    uint32_t length = 0;
    (void)keys::Reader(heard_).u32(length);
    if ((length < 1) || (length > longest)) {
      base::logWarning("A connection's program sent a message of %u bytes.", length);
      return false;
    }
    if (heard_.size() < 4 + size_t{length}) {
      break;
    }
    Bytes message(heard_.begin() + 4, heard_.begin() + 4 + static_cast<ptrdiff_t>(length));
    heard_.erase(heard_.begin(), heard_.begin() + 4 + static_cast<ptrdiff_t>(length));
    if (!answer(message[0], std::span<const uint8_t>(message).subspan(1))) {
      return false;
    }
  }
  return true;
}

bool Connection::answer(uint8_t type, std::span<const uint8_t> content) {
  if (type == SSH_MESSAGE_LOG) {
    note(content);
    return true;
  }
  if (type == SSH_MESSAGE_SIGN) {
    return signs(content);
  }
  if (begun_ && (type == SSH_MESSAGE_INPUT)) {
    host_.used(*this);
    return true;
  }
  if (begun_ && (type == SSH_MESSAGE_OPENED)) {
    return opens(content);
  }
  if (begun_ && (type == SSH_MESSAGE_RUN)) {
    return runs(content);
  }
  // The rest is SshLogin's, until it has logged someone in, and then the state is all it has left
  // to say.
  if (begun_) {
    return false;
  }
  if (type == SSH_MESSAGE_STATE) {
    std::span<const uint8_t> state;
    return loggedIn_ && keys::Reader(content).string(state) && startSession(state);
  }
  if (loggedIn_ || offering_ || (++questions_ > kMostQuestions)) {
    return false;
  }
  if (type == SSH_MESSAGE_KEY) {
    return tell(admits(content));
  }
  if (type != SSH_MESSAGE_VERIFY) {
    return false;
  }
  auto given = verifies(content);
  // The answer comes from the person instead (decided).
  offering_ = given == SSH_ASKS;
  return offering_ || tell(given);
}

bool Connection::tell(ssh_answer given) {
  auto byte = static_cast<uint8_t>(given);
  return say(SSH_MESSAGE_ANSWER, {&byte, 1});
}

ssh_answer Connection::admits(std::span<const uint8_t> content) {
  std::span<const uint8_t> key;
  if (!keys::Reader(content).string(key)) {
    return SSH_REFUSED;
  }
  auto admitted = host_.admit(key);
  Bytes named(key.begin(), key.end());
  if (!admitted) {
    admitted_.erase(named);
    return SSH_REFUSED;
  }
  auto given = admitted->asks ? SSH_ASKS : SSH_AGREED;
  admitted_[std::move(named)] = std::move(*admitted);
  return given;
}

ssh_answer Connection::verifies(std::span<const uint8_t> content) {
  keys::Reader reader(content);
  std::span<const uint8_t> key;
  std::span<const uint8_t> signature;
  std::span<const uint8_t> data;
  std::string_view algorithm;
  if (!reader.string(key) || !reader.string(signature) || !reader.string(data) ||
      !reader.text(algorithm)) {
    return SSH_REFUSED;
  }

  // Only a key the Policy service said may log in is looked at any further, as is only a request to
  // log in on this connection.
  auto admitted = admitted_.find(Bytes(key.begin(), key.end()));
  auto user = readLogin(data, identifier_, key, algorithm, host_.key());
  if ((admitted == admitted_.end()) || !user ||
      !ssh_signature_verifies(key.data(), key.size(), signature.data(), signature.size(),
                              data.data(), data.size(), std::string(algorithm).c_str())) {
    base::logInfo("%s did not prove that it holds the key it offered.", peer_.text().c_str());
    return SSH_REFUSED;
  }
  user_ = *user;
  if (admitted->second.asks) {
    host_.offer(*this, admitted->first);
    return SSH_ASKS;
  }
  loggedIn_ = admitted->second;
  return SSH_AGREED;
}

bool Connection::signs(std::span<const uint8_t> content) {
  std::span<const uint8_t> data;
  if (!keys::Reader(content).string(data) || !isHash(data)) {
    return false;
  }
  if (!begun_) {
    // The first exchange's hash is what names the connection from then on, and SshLogin takes part
    // in no other.
    if (!identifier_.empty()) {
      return false;
    }
    identifier_.assign(data.begin(), data.end());
  }
  Bytes signature;
  if (!host_.sign(data, signature)) {
    return false;
  }
  keys::Writer message;
  message.string(signature);
  return say(SSH_MESSAGE_SIGNED, message.bytes);
}

bool Connection::takeEnds(SessionTerminal &terminal) {
  auto passed = std::exchange(passed_, {});
  const auto *files = base::fileOperations();
  Handle pages{};
  Handle event{};
  HandleRights rights;
  if (passed.size() == kMostPassed) {
    if (!files->readHandle(passed[0], &pages, &rights)) {
      terminal.pages = base::Pageset(PagesetHandle(static_cast<uint64_t>(pages)));
    }
    if (!files->readHandle(passed[1], &event, &rights)) {
      terminal.event = base::Event(EventHandle(static_cast<uint64_t>(event)));
    }
  }
  for (auto &descriptor : passed) {
    discard(descriptor);
  }
  return terminal.pages.valid() && terminal.event.valid();
}

bool Connection::opens(std::span<const uint8_t> content) {
  keys::Reader reader(content);
  uint32_t opened = 0;
  SessionTerminal terminal;
  std::string_view type;
  std::string_view color;
  if (!opening_ || !reader.u32(opened) || (opened > SSH_SILENT) || !reader.u32(terminal.number) ||
      !reader.text(type) || !reader.text(color)) {
    return false;
  }
  terminal.opened = static_cast<ssh_opened>(opened);
  terminal.type = type.substr(0, kLongestType);
  terminal.color = color.substr(0, kLongestType);
  if ((terminal.opened == SSH_OPENED) && !takeEnds(terminal)) {
    return false;
  }
  std::exchange(opening_, nullptr)(std::move(terminal));
  return true;
}

bool Connection::runs(std::span<const uint8_t> content) {
  keys::Reader reader(content);
  SessionTerminal terminal;
  std::string_view command;
  std::string_view type;
  std::string_view color;
  if (!reader.u32(terminal.number) || !reader.text(command) || !reader.text(type) ||
      !reader.text(color) || !takeEnds(terminal)) {
    return false;
  }
  terminal.opened = SSH_OPENED;
  terminal.type = type.substr(0, kLongestType);
  terminal.color = color.substr(0, kLongestType);
  if (!loggedIn_->run) {
    base::logInfo("%s may not start programs as themselves.", loggedIn_->name.c_str());
    finished(terminal.number, kExitNotRun << 8,
             "run: this key cannot start system programs. Remote Login in Settings allows it.\n");
  } else if (command.size() > kLongestCommand) {
    finished(terminal.number, kExitNotRun << 8, "run: the command is too long.\n");
  } else {
    host_.run(*this, std::string(command), std::move(terminal));
  }
  return true;
}

void Connection::note(std::span<const uint8_t> content) {
  keys::Reader reader(content);
  uint32_t level = 0;
  std::string_view text;
  if (!reader.u32(level) || !reader.text(text) || (!begun_ && (++lines_ > kMostLines))) {
    return;
  }
  auto line = logged(text);
  if (begun_ && (level <= kErrorLevel)) {
    base::logWarning("%s: %s", loggedIn_->name.c_str(), line.c_str());
  } else {
    base::logInfo("%s: %s", begun_ ? loggedIn_->name.c_str() : peer_.text().c_str(), line.c_str());
  }
}
} // namespace desktop::ssh
