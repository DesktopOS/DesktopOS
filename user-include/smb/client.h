/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SMB 3.1.1 client
 *   Desktop SMB Client
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <memory>
#include <smb/crypto.h>
#include <smb/ntlm.h>
#include <smb/status.h>
#include <smb/wire.h>
#include <string>
#include <vector>

// A connection to one server, the sessions logged on over it and the shares they connect, as
// coroutines on one executor. Every call answers with an NTSTATUS, the server's or this client's
// own (<smb/status.h>). Nothing here knows about pages or the namespace. See
// services/smb-proposal.md.
//
// A Connection is shared: each Session holds it and each Tree its Session, and the coroutine
// reading its socket holds it until the socket closes. close() ends it for every holder.
namespace desktop::smb {

// What a login answers a server's challenge with: the names and NTLMv2 responses that go in the
// AUTHENTICATE message, and the session key the session's keys derive from.
struct Login {
  std::string user;
  std::string domain;
  Bytes ntResponse;
  Bytes lmResponse;
  Bytes sessionKey;
};

// Answers a challenge, as the key agent does with the password it keeps.
class Authenticator {
public:
  virtual ~Authenticator() = default;
  virtual base::Async<Status> answer(const ntlm::Challenge &challenge, Login &into) = 0;
};

// File attributes ([MS-FSCC] 2.6).
inline constexpr uint32_t kAttributeReadOnly = 0x00000001;
inline constexpr uint32_t kAttributeHidden = 0x00000002;
inline constexpr uint32_t kAttributeSystem = 0x00000004;
inline constexpr uint32_t kAttributeDirectory = 0x00000010;
inline constexpr uint32_t kAttributeArchive = 0x00000020;
inline constexpr uint32_t kAttributeNormal = 0x00000080;
inline constexpr uint32_t kAttributeReparsePoint = 0x00000400;

// Access rights ([MS-SMB2] 2.2.13.1).
inline constexpr uint32_t kReadData = 0x00000001;
inline constexpr uint32_t kWriteData = 0x00000002;
inline constexpr uint32_t kAppendData = 0x00000004;
inline constexpr uint32_t kReadAttributes = 0x00000080;
inline constexpr uint32_t kWriteAttributes = 0x00000100;
inline constexpr uint32_t kDelete = 0x00010000;
inline constexpr uint32_t kReadControl = 0x00020000;
inline constexpr uint32_t kSynchronize = 0x00100000;
inline constexpr uint32_t kGenericRead = 0x80000000;
inline constexpr uint32_t kGenericWrite = 0x40000000;
inline constexpr uint32_t kMaximumAllowed = 0x02000000;

// Share access, dispositions and options for CREATE ([MS-SMB2] 2.2.13).
inline constexpr uint32_t kShareRead = 1;
inline constexpr uint32_t kShareWrite = 2;
inline constexpr uint32_t kShareDelete = 4;
inline constexpr uint32_t kShareAll = kShareRead | kShareWrite | kShareDelete;
inline constexpr uint32_t kOpenExisting = 1;
inline constexpr uint32_t kCreateNew = 2;
inline constexpr uint32_t kOpenOrCreate = 3;
inline constexpr uint32_t kOverwrite = 4;
inline constexpr uint32_t kDirectoryFile = 0x00000001;
inline constexpr uint32_t kNonDirectoryFile = 0x00000040;
inline constexpr uint32_t kDeleteOnClose = 0x00001000;

// File times are Windows file time: 100 ns since 1601.
inline constexpr uint64_t unixSeconds(uint64_t fileTime) {
  return (fileTime < 116444736000000000ull) ? 0 : (fileTime - 116444736000000000ull) / 10000000;
}

struct Attributes {
  uint64_t created = 0;
  uint64_t accessed = 0;
  uint64_t written = 0;
  uint64_t changed = 0;
  uint64_t size = 0;
  uint64_t allocation = 0;
  uint32_t attributes = 0;

  bool directory() const { return attributes & kAttributeDirectory; }
};

// One name a directory listing gave. `fileId` is the server's identifier for the file.
struct Entry {
  std::string name;
  uint64_t fileId = 0;
  Attributes attributes;
};

// An open handle on the server.
struct FileId {
  uint64_t persistent = 0;
  uint64_t volatileId = 0;
};

// What CREATE is asked for. `path` is relative to the share, with '/' between names; empty names
// its root.
struct Open {
  std::string path;
  uint32_t access = kReadData | kReadAttributes | kSynchronize;
  uint32_t shareAccess = kShareAll;
  uint32_t disposition = kOpenExisting;
  uint32_t options = 0;
  uint32_t attributes = 0;
};

struct Opened {
  FileId id;
  Attributes attributes;
};

// Free space, as FileFsFullSizeInformation reports it.
struct Space {
  uint64_t totalUnits = 0;
  uint64_t availableUnits = 0;
  uint32_t sectorsPerUnit = 0;
  uint32_t bytesPerSector = 0;
};

// A share a server lists ([MS-SRVS] SHARE_INFO_1).
struct Share {
  std::string name;
  std::string remark;
  uint32_t type = 0;

  // Whether it holds files, rather than being a printer, a device or the IPC$ pipe share, and is
  // not one of Windows' administrative shares, such as C$.
  bool disk() const { return (type & 0x0fffffff) == 0; }
  bool special() const { return type & 0x80000000; }
};

class Session;
class Tree;

class Connection : public std::enable_shared_from_this<Connection> {
public:
  // Connects to `host`, a name or an address, on `port`, and negotiates SMB 3.1.1. Names are
  // looked up through the network service, so this never blocks the executor.
  static base::Async<Status> open(base::Executor &executor, std::string host, uint16_t port,
                                  std::shared_ptr<Connection> &into);

  ~Connection();
  Connection(const Connection &) = delete;
  Connection &operator=(const Connection &) = delete;

  // Logs a session on, with `authenticator` answering the server's challenge. A server that logs
  // the session on as a guest or anonymously, which cannot sign, is refused with kLogonFailure.
  base::Async<Status> logon(Authenticator &authenticator, std::shared_ptr<Session> &into);

  // Ends the connection: every request in flight, and every one after, fails with
  // kConnectionDisconnected.
  void close();

  // Why the connection ended, or kSuccess while it has not.
  Status failure() const;

  const std::string &host() const;
  Cipher cipher() const;
  Signing signing() const;
  uint32_t maxRead() const;
  uint32_t maxWrite() const;
  uint32_t maxTransact() const;

  struct State;

private:
  explicit Connection(std::shared_ptr<State> state);
  std::shared_ptr<State> state_;
  friend class Session;
  friend class Tree;
};

class Session : public std::enable_shared_from_this<Session> {
public:
  ~Session();
  Session(const Session &) = delete;
  Session &operator=(const Session &) = delete;

  // Connects the share named `share`. With `encrypt`, every request to it is encrypted whether or
  // not the server asks for that; kNotSupported if the server encrypts nothing.
  base::Async<Status> connect(std::string share, bool encrypt, std::shared_ptr<Tree> &into);

  // The shares the server lists, through its srvsvc pipe on IPC$.
  base::Async<Status> shares(std::vector<Share> &into);

  base::Async<Status> logoff();

  uint64_t id() const;
  // Whether the server encrypts everything in the session.
  bool encrypted() const;
  const std::shared_ptr<Connection> &connection() const { return connection_; }

  struct State;

private:
  Session(std::shared_ptr<Connection> connection, std::shared_ptr<State> state);
  std::shared_ptr<Connection> connection_;
  std::shared_ptr<State> state_;
  friend class Connection;
  friend class Tree;
};

class Tree {
public:
  ~Tree();
  Tree(const Tree &) = delete;
  Tree &operator=(const Tree &) = delete;

  base::Async<Status> create(const Open &open, Opened &into);
  base::Async<Status> close(FileId file);

  // Reads up to `length` bytes at `offset`, at most maxRead() of them, into `into`, which says
  // how many arrived; kEndOfFile at or past the end.
  base::Async<Status> read(FileId file, uint64_t offset, uint32_t length, Bytes &into);

  // Writes `data` at `offset`, at most maxWrite() bytes of it, answering how many the server took.
  base::Async<Status> write(FileId file, uint64_t offset, std::span<const uint8_t> data,
                            uint32_t &written);

  // Has the server make what was written to a file durable.
  base::Async<Status> flush(FileId file);

  // Sets a file's length.
  base::Async<Status> setLength(FileId file, uint64_t length);

  // Sets a file's times and attributes (FileBasicInformation). A time of zero, or attributes of
  // zero, leave that one as it is; attributes of kAttributeNormal clear them all.
  base::Async<Status> setBasic(FileId file, uint64_t written, uint32_t attributes);

  // Has an open file or directory deleted once its last handle closes (FileDispositionInformation).
  // A directory that is not empty is refused with kDirectoryNotEmpty, as delete-on-close asked for
  // when opening it would not be.
  base::Async<Status> setDeleting(FileId file);

  // Gives an open file or directory the path `to`, relative to the share, replacing what is there
  // with `replace`.
  base::Async<Status> rename(FileId file, const std::string &to, bool replace);

  // Every entry of an open directory but "." and "..".
  base::Async<Status> list(FileId directory, std::vector<Entry> &into);

  // Waits until a name in an open directory is added, removed or renamed, or a file's length,
  // time or attributes change (CHANGE_NOTIFY), which may take any time; the server holds changes
  // made between waits on the same handle. kNotifyEnumDirectory when it lost track of what
  // changed, kNotifyCleanup once the handle closes. What changed is not read: a caller lists the
  // directory again.
  base::Async<Status> notify(FileId directory);

  base::Async<Status> attributes(FileId file, Attributes &into);
  base::Async<Status> space(FileId file, Space &into);

  // The server's identifier for an open file, as directory listings give it
  // (FileInternalInformation): zero where the server has none.
  base::Async<Status> identity(FileId file, uint64_t &into);

  // An FSCTL: `input` sent, at most `limit` bytes answered into `output`. kBufferOverflow, with
  // what fit, when a named pipe holds more.
  base::Async<Status> control(FileId file, uint32_t code, std::span<const uint8_t> input,
                              uint32_t limit, Bytes &output);

  base::Async<Status> disconnect();

  const std::string &share() const;
  uint32_t id() const;
  // The access the server says the session has to the share's root.
  uint32_t maximalAccess() const;
  bool encrypted() const;
  const std::shared_ptr<Session> &session() const { return session_; }

  struct State;

private:
  Tree(std::shared_ptr<Session> session, std::shared_ptr<State> state);
  std::shared_ptr<Session> session_;
  std::shared_ptr<State> state_;
  friend class Session;
};
} // namespace desktop::smb
