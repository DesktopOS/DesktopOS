/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Connections to Docker's socket
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace desktop::machines::service {

// A program's connection to Docker's socket, /dev/docker, relayed to the engine in Linux on a
// session of its own. What the program sends is read as the HTTP requests of Docker's API, so that
// the host's folders a container or volume binds are shared with Linux before the request reaches
// the engine, and one Linux is not given is answered with an error saying so. The session is had at
// the first request, which starts Linux if it is not running; if it cannot be, each request is
// answered with why. After a request that upgrades the connection, as attaching to a container
// does, the bytes are passed on unread. See services/machines.md#docker.
class DockerRelay : public std::enable_shared_from_this<DockerRelay> {
public:
  // A session to the engine, or why there is none, as Machines.run's statuses say.
  using Open = std::function<base::Async<std::pair<SystemCallError, base::Channel>>()>;

  // Shares the folder that holds a path of the host's with Linux, asking the person where it is
  // not yet, and says whether it is shared.
  using Share = std::function<base::Async<bool>(std::string path)>;

  DockerRelay(base::Executor &executor, base::Channel client, Open open, Share share);

  void start();

  // The host's paths among what a request to create a container or a volume binds, in the order
  // named: the sources of HostConfig's Binds and of bind Mounts, and the device of a local volume
  // bound to one. Exposed for tests.
  static std::vector<std::string> boundPaths(std::string_view target, std::string_view body);

  // The path of a request's target, without its query or the API version before it, as
  // "/containers/create". Exposed for tests.
  static std::string_view endpoint(std::string_view target);

private:
  // Where reading the program's bytes is.
  enum class State {
    kHead,
    kBody,
    kChunkSize,
    kChunkData,
    kChunkEnd,
    kTrailers,
    kPassing,
  };

  base::Task fromClient(std::shared_ptr<DockerRelay> self);
  base::Task fromGuest(std::shared_ptr<DockerRelay> self);

  // Reads what of pending_ is a whole part of a request, and passes it on or answers it; false once
  // the connection is to end.
  base::Async<bool> take();

  // Called with a request's head as it is read, which is passed on unless the request is held, and
  // again without one once the request has been read whole: a request held is then passed on, once
  // what it binds is shared, or answered.
  base::Async<bool> request(std::string head, bool whole);

  // Takes a part of a held request's body: `raw` as it was sent and `data` as its chunks decode. A
  // body longer than kMostBody is no longer held, and is passed on.
  base::Async<bool> hold(std::string_view raw, std::string_view data);

  // Sends the guest `bytes`, having the session first; false if it cannot be had or has ended.
  base::Async<bool> toGuest(std::string_view bytes);
  // Sends the program an empty message, the end of what it will be sent.
  base::Async<bool> markClient();
  base::Async<bool> markGuest();

  // Answers the program's request with `status` and an error message, as the engine does.
  base::Async<bool> answer(int status, const std::string &message, bool closing);

  base::Async<bool> write(ChannelHandle channel, std::string_view bytes);
  void end();

  base::Executor &executor_;
  base::Channel client_;
  base::Channel guest_;
  Open open_;
  Share share_;

  // What the program sent that has not been read as a request yet, and where reading is.
  std::string pending_;
  State state_ = State::kHead;
  uint64_t remaining_ = 0;

  // The target of the request being read; and for one whose body is read before it is passed on,
  // what has been read, raw and as the body's chunks decode.
  std::string target_;
  bool holding_ = false;
  std::string held_;
  std::string decoded_;

  // Whether the request being read upgrades the connection, after which bytes are passed on unread.
  bool upgrading_ = false;

  // Whether the session has been asked for, and whether the connection has ended.
  bool opened_ = false;
  bool ended_ = false;
};
} // namespace desktop::machines::service
