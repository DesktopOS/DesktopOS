/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Awaitable coroutines
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/readylink.h>
#include <coroutine>
#include <exception>
#include <utility>

namespace desktop::base {

// Awaitable coroutine result. Await the temporary where it is created: await_resume moves
// out its value and destruction at the end of the expression releases the frame.
// Exceptions are stored and rethrown in the awaiting coroutine. Detached Task instead
// terminates on an unhandled exception because it has no awaiting caller.
template <typename T> class Async {
public:
  struct promise_type;
  using Frame = std::coroutine_handle<promise_type>;

  struct promise_type : ReadyLink {
    // These names are required by the language.
    T value{};
    std::exception_ptr thrown;
    std::coroutine_handle<> waiter;

    Async get_return_object() noexcept { return Async(Frame::from_promise(*this)); }

    // Eager, unlike Task: the caller wants the answer, so it runs until it must wait instead of
    // going through the ready queue first.
    std::suspend_never initial_suspend() const noexcept { return {}; }

    // Suspends rather than destroying the frame, so the value survives to be taken, and transfers
    // control directly to the awaiting coroutine rather than through the loop.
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

  // The value of a coroutine that finished without suspending, as one does when every await in it
  // is a blocking RPC client's call (see base::rpc::Client), so code that is not a coroutine can
  // call it. Terminates if it is still suspended, since nothing would resume it.
  T wait() {
    if (!frame_.done()) {
      std::terminate();
    }
    return await_resume();
  }

private:
  Frame frame_;
};
} // namespace desktop::base
