/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kept log
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <atomic>
#include <base/executor.h>
#include <coroutine>
#include <cstdint>
#include <pthread.h>
#include <string>
#include <vector>

namespace desktop::logger {

// Keeps the kernel's copy of the debug port in a file on the home volume, once asked to. See
// services/output.md.
//
// The file is written on a thread of its own, never the executor's. Every program's first line
// waits for the executor to answer it, and that includes the file system this writes through, so
// an executor waiting on a write could wait on a program waiting on it.
//
// Requests are awaited from the executor. The thread answers each by sending a kUser packet keyed
// by the suspended coroutine to the executor's port; the executor's stray handler passes it to
// resume.
class Keeper {
public:
  explicit Keeper(PortHandle port) : port_(port) {}

  // Awaited by an RPC handler; resumes it once the request is done.
  class Request {
  public:
    Request(Keeper &keeper, bool open) : keeper_(keeper), open_(open) {}
    bool await_ready() const { return false; }
    void await_suspend(std::coroutine_handle<> handle) {
      keeper_.submit(reinterpret_cast<uintptr_t>(handle.address()), open_);
    }
    void await_resume() const {}

  private:
    Keeper &keeper_;
    bool open_;
  };

  // Starts keeping: chooses the file, moving the previous one aside, and stores everything so far.
  // Starts the thread on first use. Later calls only store.
  Request keep() { return Request(*this, true); }

  // Stores everything the kernel has kept so far. Only meaningful once keeping; see keeping().
  Request sync() { return Request(*this, false); }

  // Whether keep was called, so sync can answer at once on a boot that keeps nothing.
  bool keeping() const { return started_.load(std::memory_order_acquire); }

  // Resumes the coroutine a completion packet names.
  static void resume(const PortPacket &packet);

private:
  struct Waiting {
    uintptr_t key;
    bool open;
  };

  void submit(uintptr_t key, bool open);
  static void *run(void *self);
  void loop();

  // The file and what has been copied into it; used only by the thread.
  void open();
  void drain();
  bool append(const char *text, size_t length);

  PortHandle port_;
  std::atomic<bool> started_{false};
  pthread_t thread_{};

  pthread_mutex_t lock_ = PTHREAD_MUTEX_INITIALIZER;
  std::vector<Waiting> waiting_;

  // Raised with each request and waited on by the thread, which also wakes each interval.
  int requests_ = 0;

  std::string path_;
  int file_ = -1;
  uint64_t position_ = 0;
  uint64_t written_ = 0;
  bool opened_ = false;
  bool full_ = false;
  bool failed_ = false;
};
} // namespace desktop::logger
