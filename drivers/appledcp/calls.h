/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Calls between a Mac's display coprocessor and its driver
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <span>
#include <string>
#include <vector>

// How the coprocessor and its driver call each other: each writes the name of a function and its
// input into memory the two share, says so with a message, and is told the same way that the output
// is there. Without the mailbox: what arrives goes in, and what to send comes out. See
// drivers/README.md#a-macs-built-in-display.
namespace desktop::apple_dcp {
// The memory they share.
constexpr size_t kSharedSize = 0x100000;

class Calls {
public:
  // Called once a function returns, with its output, or with `returned` false if it never will.
  using Done = std::function<void(bool returned, std::span<const uint8_t> output)>;

  // Called by the coprocessor: a function's number, its input, and where its output goes, which is
  // zeroed. Returns whether it has been answered. If not, `answered` has to be called for it, from
  // within whatever else is going on, once it has been.
  using Handler = std::function<bool(unsigned number, std::span<const uint8_t> input,
                                     std::span<uint8_t> output)>;

  // `shared` is the memory as the driver has it, and `send` sends a message.
  Calls(uint8_t *shared, std::function<void(uint64_t)> send, Handler handler)
      : shared_(shared), send_(std::move(send)), handler_(std::move(handler)) {}

  // What tells the coprocessor where the memory is, by the address it uses.
  static uint64_t introduce(uint64_t address);

  // Takes a message. False for one that makes no sense, after which nothing more should be sent.
  bool take(uint64_t message);

  // Whether the coprocessor has said that it is ready for calls.
  bool ready() const { return ready_; }

  // Calls a function of the coprocessor's, such as "A407". Calls are made one after another, except
  // that one made from `whileAnswering` is made at once.
  void call(const char *name, std::vector<uint8_t> input, size_t outputSize, Done done);

  // The same for a call that is part of answering one of the coprocessor's that is not answered
  // yet, which waits for it.
  void callWhileAnswering(const char *name, std::vector<uint8_t> input, size_t outputSize,
                          Done done);

  // Answers the call of the coprocessor's made last that is not answered yet.
  void answered();

  // Forgets every call, telling those who made them.
  void abandon();

  // Why the last message made no sense.
  const std::string &failure() const { return failure_; }

private:
  // A call in progress, whose output is in the shared memory once it has returned. Ours has `done`.
  struct Frame {
    uint8_t *output = nullptr;
    size_t outputSize = 0;
    size_t end = 0;
    bool ours = false;
    Done done;
  };

  struct Waiting {
    std::string name;
    std::vector<uint8_t> input;
    size_t outputSize = 0;
    Done done;
  };

  // The ways in which one calls the other, each a stack: a call made while answering another is on
  // the same one.
  static constexpr unsigned kContexts = 8;

  bool fail(const char *why);
  bool takeCall(unsigned context, size_t offset, size_t length);
  bool takeReturn(unsigned context);
  void begin(unsigned context, Waiting call);
  void next();

  uint8_t *shared_;
  std::function<void(uint64_t)> send_;
  Handler handler_;
  std::vector<Frame> stacks_[kContexts];
  std::deque<Waiting> waiting_;
  bool ready_ = false;
  std::string failure_;
};
} // namespace desktop::apple_dcp
