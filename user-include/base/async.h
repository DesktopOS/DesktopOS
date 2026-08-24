/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Awaitable coroutines
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <coroutine>
#include <exception>
#include <utility>

namespace desktop::base {

// A coroutine that answers a question, and can be awaited.
//
// <base/executor.h>'s Task deliberately cannot be: it is detached, so final_suspend destroys the
// frame and there is nowhere to record who was waiting. That is right for something spawned onto an
// executor and wrong for something called to get an answer -- a service handler that has to read a
// disk before it can reply is asking a question, and the code that reads the disk is wanted from
// more than one handler. This is what lets that code be written once, as a coroutine that returns a
// value, with the awaits where the reads are.
//
// The frame lives until the awaiting expression ends, which is what makes `co_await f(...)` on a
// temporary correct: the value is moved out of the promise in await_resume, and the destructor that
// runs at the end of the full expression frees the frame. Do not store one of these and await it
// later -- await it where it is made.
//
// An exception is carried rather than terminated on, and rethrown in the awaiting coroutine. That
// is the difference that matters against Task, whose unhandled_exception has nobody to deliver to:
// a handler is already a place where a throw becomes an error reply, so a question that fails
// should reach it the way any other failure does.
template <typename T> class Async {
public:
  struct promise_type;
  using Frame = std::coroutine_handle<promise_type>;

  struct promise_type {
    // The names below are the language's rather than a style choice.
    T value{};
    std::exception_ptr thrown;
    std::coroutine_handle<> waiter;

    Async get_return_object() noexcept { return Async(Frame::from_promise(*this)); }

    // Eager, unlike Task: this was called to get an answer, so running until it first has to wait
    // is what was asked for rather than a trip through the ready queue first.
    std::suspend_never initial_suspend() const noexcept { return {}; }

    // Suspends rather than destroying, so the value survives to be taken, and hands control
    // straight to whoever was waiting rather than going back through the loop.
    struct Finish {
      bool await_ready() const noexcept { return false; }

      std::coroutine_handle<> await_suspend(Frame self) const noexcept {
        auto waiter = self.promise().waiter;
        return waiter ? waiter : std::noop_coroutine();
      }

      void await_resume() const noexcept {}
    };

    Finish final_suspend() noexcept { return {}; }
    void return_value(T produced) { value = std::move(produced); }
    void unhandled_exception() noexcept { thrown = std::current_exception(); }
  };

  explicit Async(Frame frame) noexcept : frame_(frame) {}
  Async(const Async &) = delete;
  Async &operator=(const Async &) = delete;

  ~Async() {
    if (frame_) {
      frame_.destroy();
    }
  }

  bool await_ready() const noexcept { return frame_.done(); }
  void await_suspend(std::coroutine_handle<> waiter) noexcept { frame_.promise().waiter = waiter; }

  T await_resume() {
    if (frame_.promise().thrown) {
      std::rethrow_exception(frame_.promise().thrown);
    }

    return std::move(frame_.promise().value);
  }

private:
  Frame frame_;
};
} // namespace desktop::base
