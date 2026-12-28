/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   One connection from another computer
 *   SSH Server
 **********************************************************/
#pragma once
#include "guard.h"
#include "protocol.h"
#include <atomic>
#include <base/event.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/spawn.h>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::ssh {

using Bytes = std::vector<uint8_t>;

// The exit codes of a client's `run` that started nothing, as a shell gives them: for a program
// that may not be run, and for one that is not there.
inline constexpr int kExitNotRun = 126;
inline constexpr int kExitNotFound = 127;

// What a key that may log in may do, as the Policy service keeps it.
struct AdmittedKey {
  // The public key as ssh::PublicKey::text writes it, and what the person calls it.
  std::string key;
  std::string name;

  // The sandbox profile its session runs under, and whether it may start programs as themselves.
  std::string profile;
  bool run = false;

  // Whether the person at the computer has to agree first, once the client has proved it holds the
  // key, until when nothing above is known.
  bool asks = false;
};

// A terminal in a session for a program SshServer starts there, or has the Open service start: the
// number SshSession knows it by, the end programs have, and TERM and COLORTERM as the client has
// them. See services/ssh.md#a-second-terminal.
struct SessionTerminal {
  ssh_opened opened = SSH_NO_TERMINAL;
  uint32_t number = 0;
  base::Pageset pages;
  base::Event event;
  std::string type;
  std::string color;
};

class Connection;

// What a connection asks of the server it belongs to, from the connection's own thread.
class Host {
public:
  virtual ~Host() = default;

  // This computer's public key, as SSH sends keys, and its signature of `data`, as SSH sends those.
  virtual const Bytes &key() const = 0;
  virtual bool sign(std::span<const uint8_t> data, Bytes &signature) = 0;

  // What the key a client offers may do, or nothing for one that may not log in.
  virtual std::optional<AdmittedKey> admit(std::span<const uint8_t> key) = 0;

  // Has the person asked about a key that `asks`, and the connection told what they said
  // (Connection::decided).
  virtual void offer(Connection &connection, const Bytes &key) = 0;

  // The environment what a session starts begins with.
  virtual const std::vector<std::string> &environment() const = 0;

  // How long a connection from `address` waits before it is answered.
  virtual std::chrono::seconds wait(const Address &address) = 0;

  // Once a client has logged in, before its session starts, each time it has sent the session
  // something, though not oftener than every ten seconds, and once a connection has ended, the last
  // thing its thread does.
  virtual void began(Connection &connection) = 0;
  virtual void used(Connection &connection) = 0;

  // Has `command` run as itself on `terminal`, for a key that may (AdmittedKey::run), and the
  // connection told of its program and of its end.
  virtual void run(Connection &connection, std::string command, SessionTerminal terminal) = 0;
  virtual void ended(Connection &connection) = 0;
};

// A client's connection, which run() serves until it ends: passing its bytes on to SshLogin, and
// once a key's holder has logged in, to SshSession, neither of which reaches the network. What they
// ask comes over a socket of its own (protocol.h). See services/ssh.md#the-programs.
class Connection {
public:
  // `client` is the connection's socket, which this closes, and `session` the number the Loader
  // knows its programs by.
  Connection(Host &host, int client, const Address &peer, uint16_t peerPort, const Address &local,
             uint16_t localPort, uint64_t session);
  ~Connection();

  Connection(const Connection &) = delete;
  Connection &operator=(const Connection &) = delete;

  void run();

  // Has it end, from any thread. What it had running is told that its terminal is gone.
  void end();

  // From any thread, each of which only leaves word for the connection's own. Opens a second
  // terminal over the one the client last typed at, and gives `opened` it, or why there is none, on
  // whichever thread that is found out; says which program has a terminal of the session; and says
  // that a command it was to run has ended, with its status as waitpid gives one, or could not be
  // started, with what to say of that.
  void openTerminal(std::function<void(SessionTerminal)> opened);
  void started(uint32_t terminal, base::Process program);
  void finished(uint32_t terminal, int status, std::string text);

  // As those: what the key the person was asked about may do, or nothing if it may not log in.
  void decided(std::optional<AdmittedKey> key);

  const Address &peer() const { return peer_; }
  const Address &local() const { return local_; }
  uint64_t session() const { return session_; }

  // What logged in, once began() is called with it.
  const std::optional<AdmittedKey> &loggedIn() const { return loggedIn_; }

private:
  // One direction of the bytes passed on: what was read and is not written yet.
  struct Passing {
    Bytes buffer;
    size_t start = 0;
    size_t end = 0;

    // Whether nothing more comes, and whether the other side was told so.
    bool ended = false;
    bool told = false;

    bool room() const { return !ended && (end - start < buffer.size()); }
    bool waiting() const { return start < end; }
  };

  // The program that serves the connection now.
  struct Program {
    uint64_t process = 0;
    int control = -1;
  };

  // How a program is started: what it may do, whether as a profile launch, the session it belongs
  // to, and its environment.
  struct Launch {
    const base::SpawnRestriction *restriction = nullptr;
    bool profile = false;
    uint64_t remote = 0;
    const std::vector<std::string> *environment = nullptr;
  };

  // Waits before the connection is answered, and false if it was ended meanwhile.
  bool pause(std::chrono::seconds time);

  // Passes bytes on and answers what the program asks until either side is done or it is ended, and
  // then sends the client the last of what the program wrote.
  void serve();
  void drain();

  // Each false once the connection cannot go on.
  bool startLogin();
  bool startSession(std::span<const uint8_t> state);
  bool start(const char *name, const Launch &launch, const Bytes &message);
  bool hear();
  bool answer(uint8_t type, std::span<const uint8_t> content);
  bool tell(ssh_answer given);
  ssh_answer admits(std::span<const uint8_t> content);
  ssh_answer verifies(std::span<const uint8_t> content);
  bool signs(std::span<const uint8_t> content);
  void note(std::span<const uint8_t> content);
  bool say(uint8_t type, std::span<const uint8_t> content, int descriptor = -1);
  bool opens(std::span<const uint8_t> content);
  bool runs(std::span<const uint8_t> content);

  // The end of a terminal the two descriptors received longest ago hold, which this closes.
  bool takeEnds(SessionTerminal &terminal);

  // Leaves `task` for the connection's thread, and does what was left for it.
  void leave(std::function<void()> task);
  void work();

  static bool take(int from, Passing &passing);
  static bool give(int to, Passing &passing);

  void stopProgram();

  Host &host_;
  int client_;
  int wake_;
  const Address peer_;
  const uint16_t peerPort_;
  const Address local_;
  const uint16_t localPort_;
  const uint64_t session_;
  std::atomic<bool> ending_ = false;

  // The socket the client's bytes go to the program over: this end, and the program's, which is
  // kept from SshLogin for SshSession, with whatever SshLogin has not read.
  int relay_ = -1;
  int served_ = -1;
  Program program_;
  Passing in_;
  Passing out_;

  // What it has said that is not a whole message yet, and the descriptors that came with it.
  Bytes heard_;
  std::vector<int> passed_;

  // What SshLogin has asked: the hash that names the connection, which this computer signed, the
  // keys that may log in, and the user name given with the one that did.
  Bytes identifier_;
  std::map<Bytes, AdmittedKey> admitted_;
  unsigned questions_ = 0;

  // Whether the person is being asked about a key, whose answer SshLogin waits for.
  bool offering_ = false;
  unsigned lines_ = 0;
  std::optional<AdmittedKey> loggedIn_;
  std::string user_;

  // Whether SshSession serves it now.
  bool begun_ = false;

  // Who waits for a second terminal. SshSession opens one at a time.
  std::function<void(SessionTerminal)> opening_;

  // What other threads left for this one, until it has ended.
  std::mutex tasksLock_;
  std::vector<std::function<void()>> tasks_;
};
} // namespace desktop::ssh
