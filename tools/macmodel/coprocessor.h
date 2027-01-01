/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: coprocessors
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// One of the Mac's coprocessors as its mailbox shows it, up to the endpoint that is its own work.
// Each device that has one takes its lock around every call.
namespace desktop::macmodel {
class Coprocessor {
public:
  // Raises `line` while there is a message to read. With `shared` it asks for the memory it logs
  // to, which `shared` finds, stopping the run if it may not reach it. Without, it has memory of
  // its own. `hear` takes the messages for its own endpoint, which is number `endpoint`, or is null
  // if it has none it is sent any for. `more` has a bit for each other endpoint of its own, from 32
  // on, whose messages `hearMore` takes.
  constexpr Coprocessor(uint32_t line, uint8_t *(*shared)(uint64_t address, uint64_t size),
                        void (*hear)(uint64_t message), uint32_t endpoint = 32, uint32_t more = 0,
                        void (*hearMore)(uint32_t endpoint, uint64_t message) = nullptr)
      : line_(line), shared_(shared), hear_(hear), endpoint_(endpoint),
        own_(more | (1u << (endpoint - 32))), hearMore_(hearMore) {}

  bool running() const { return running_; }
  bool awake() const { return running_ && (step_ == kAwake); }

  // Its processor is started, from a reset, or stopped, once it is asleep.
  void run(bool run);
  void reset();

  // One the boot loader left running, and asleep.
  void leaveAsleep();

  // The mailbox's registers.
  uint64_t readMailbox(uint64_t offset);
  void writeMailbox(uint64_t offset, uint64_t value);

  // Sends a message from its own endpoint, or from another.
  void say(uint64_t message) { say(endpoint_, message); }
  void say(uint64_t endpoint, uint64_t data);

private:
  // It says hello, lists its endpoints, asks for memory to log to and then is awake, each once the
  // last has been answered.
  enum Step : uint32_t {
    kStopped,
    kHello,
    kFirstEndpoints,
    kLastEndpoints,
    kMemory,
    kEntry,
    kAwake,
    kAsleep
  };
  static constexpr uint32_t kMost = 64;
  struct Mail {
    uint64_t data;
    uint64_t endpoint;
  };

  void sayHello();
  void wake();
  void writeEntry();
  void hearManagement(uint64_t data);
  void hearMemory(uint32_t endpoint, uint64_t data);
  void hear(uint64_t data, uint64_t endpoint);

  uint32_t line_;
  uint8_t *(*shared_)(uint64_t, uint64_t);
  void (*hear_)(uint64_t);
  uint32_t endpoint_;
  uint32_t own_;
  void (*hearMore_)(uint32_t, uint64_t);
  Mail mails_[kMost] = {};
  uint32_t first_ = 0;
  uint32_t count_ = 0;
  uint64_t sent_ = 0;
  uint32_t step_ = kStopped;
  bool running_ = false;
  bool wanted_ = false;
  bool joined_ = false;

  // A bit for each endpoint started, and for each given memory, and for each of its own started.
  uint32_t started_ = 0;
  uint32_t given_ = 0;
  uint32_t opened_ = 0;
  uint64_t log_ = 0;
};
} // namespace desktop::macmodel
