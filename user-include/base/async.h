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

// Awaitable coroutine result. Await the temporary where it is created: await_resume moves
// out its value and destruction at the end of the expression releases the frame.
// Exceptions are stored and rethrown in the awaiting coroutine. Detached Task instead
// terminates on an unhandled exception because it has no awaiting caller.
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
