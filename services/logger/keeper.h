/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kept log
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <atomic>
#include <base/delivery.h>
#include <base/executor.h>
#include <cerrno>
#include <coroutine>
#include <cstdint>
#include <pthread.h>
#include <string>
#include <utility>
#include <vector>

namespace desktop::logger {

// Keeps the kernel's copy of the debug port in a file chosen by the caller, once asked to. See
// services/output.md.
//
// The file is written on a thread of its own, never the executor's. Every program's first line
// waits for the executor to answer it, and that includes the file system this writes through, so
// an executor waiting on a write could wait on a program waiting on it.
//
// Requests are awaited from the executor, and the thread answers each through a Delivery, which
// resumes its caller there. A keep answers with 0 once the file is open, or the errno opening it
// failed with, in which case a later keep tries again.
class Keeper {
public:
  explicit Keeper(base::Executor &executor) : executor_(executor) {}

  // Awaited by an RPC handler; resumes it once the request is done.
  class Request {
  public:
    Request(Keeper &keeper, std::string path, bool open)
        : keeper_(keeper), done_(keeper.executor_), path_(std::move(path)), open_(open) {}
    bool await_ready() const { return false; }
    bool await_suspend(std::coroutine_handle<> handle) {
      keeper_.submit(done_.sender(), std::move(path_), open_);
      return done_.await_suspend(handle);
    }
    // 0, or the errno a keep failed to open the file with. EIO when the thread could not start.
    int await_resume() { return done_.await_resume().value_or(EIO); }

  private:
    Keeper &keeper_;
    base::Delivery<int> done_;
    std::string path_;
    bool open_;
  };

  // Starts keeping at an absolute path, moving the previous file aside, and stores the bytes the
  // kernel still retains. Starts the thread on first use. Until a call opens the file, each tries
  // again, at its own path; once one has, later calls only store.
  Request keep(std::string path) { return Request(*this, std::move(path), true); }

  // Stores everything the kernel has kept so far. Only meaningful once keeping; see keeping().
  Request sync() { return Request(*this, {}, false); }

  // Whether keep was called, so sync can answer at once on a boot that asks for nothing.
  bool keeping() const { return started_.load(std::memory_order_acquire); }

private:
  struct Waiting {
    base::Delivery<int>::Sender done;
    std::string path;
    bool open;
  };

  void submit(base::Delivery<int>::Sender done, std::string path, bool open);
  static void *run(void *self);
  void loop();

  // The file and what has been copied into it; used only by the thread.
  int open(const std::string &path);
  void drain();
  bool append(const char *text, size_t length);

  base::Executor &executor_;
  std::atomic<bool> started_{false};
  pthread_t thread_{};

  pthread_mutex_t lock_ = PTHREAD_MUTEX_INITIALIZER;
  std::vector<Waiting> waiting_;

  // Raised with each request and waited on by the thread, which also wakes each interval.
  int requests_ = 0;

  std::string path_;
  int file_ = -1;

  // Whether a keep opened the file. A file closed after a failed write is not opened again.
  bool kept_ = false;
  uint64_t position_ = 0;
  uint64_t written_ = 0;
  bool full_ = false;
  bool failed_ = false;
};
} // namespace desktop::logger
