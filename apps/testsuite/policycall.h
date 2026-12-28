/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A call to the Policy service that is withdrawn
 *   Desktop Test Suite
 **********************************************************/
#pragma once
#include <base/executor.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <policy.capnp.h>
#include <policy.rpc.h>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// What asks the person, whom the suite has none of: the call is made on a connection of its own and
// a thread of its own, and closing the connection withdraws it.
namespace desktop::policy_test {

class PolicyCall {
public:
  using Make = std::function<base::Async<SystemCallError>(rpc::Policy::Client &)>;

  explicit PolicyCall(Make make) : make_(std::move(make)) {
    executor_.spawn(call());
    thread_ = std::thread([this] { executor_.run(); });
  }
  ~PolicyCall() { withdraw(); }
  PolicyCall(const PolicyCall &) = delete;
  PolicyCall &operator=(const PolicyCall &) = delete;

  // Closes the connection, if the call has not been answered, and waits for it to be over.
  void withdraw() {
    if (thread_.joinable()) {
      executor_.post([this] {
        withdrawn_ = true;
        if (transport_) {
          transport_->close();
        }
      });
      thread_.join();
    }
  }

private:
  base::Task call() {
    auto opened = co_await base::openService(executor_, "policy");
    if (opened.ok() && !withdrawn_) {
      transport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                       rpc::Policy::kInterfaceId);
      rpc::Policy::Client policy(*transport_);
      transport_->start();
      (void)co_await make_(policy);
      transport_->close();
    }
    executor_.stop();
  }

  Make make_;
  base::Executor executor_;
  std::unique_ptr<base::rpc::Client> transport_;
  bool withdrawn_ = false;
  std::thread thread_;
};

// An Ed25519 public key as SSH sends it, of 32 bytes of `byte`, which nobody holds the other half
// of.
inline std::vector<uint8_t> nobodysKey(uint8_t byte) {
  constexpr std::string_view kType = "ssh-ed25519";
  std::vector<uint8_t> key = {0, 0, 0, static_cast<uint8_t>(kType.size())};
  key.insert(key.end(), kType.begin(), kType.end());
  key.insert(key.end(), {0, 0, 0, 32});
  key.insert(key.end(), 32, byte);
  return key;
}

// Whether a key that is not kept comes to be one that the person would be asked about, or with
// `asks` false, to be one that may not log in.
inline bool comesToAsk(rpc::Policy::Client &policy, bool asks) {
  const auto key = nobodysKey(9);
  auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (std::chrono::steady_clock::now() < until) {
    auto request = policy.admitRemoteKeyRequest();
    request.setKey(capnp::Data::Reader(key.data(), key.size()));
    auto answer = request.send().wait();
    if ((answer.ok() && answer.results().getAdding()) == asks) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}

// Waits for a computer to add, for `policy_test::PolicyCall`.
inline base::Async<SystemCallError> addComputer(rpc::Policy::Client &policy) {
  auto request = policy.addRemoteComputerRequest();
  request.setProfile("Agent");
  co_return (co_await request.send()).status();
}
} // namespace desktop::policy_test
