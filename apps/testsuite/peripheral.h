/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A simulated Bluetooth peripheral
 *   Desktop Test Suite
 **********************************************************/
#pragma once
#include <arpa/inet.h>
#include <base/commandline.h>
#include <cstdlib>
#include <netinet/in.h>
#include <optional>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace desktop::bluetooth_test {

// The simulated peripherals, in the order of PERIPHERALS in tools/run.py.
enum class Simulated : size_t { kMouse, kKeyboard, kPhone, kGamepad, kHeadphones };

// The control port of one, from `btports`, which lists them all; nothing in a run without them.
inline std::optional<uint16_t> controlPort(Simulated peripheral) {
  auto ports = base::commandLineOption("btports");
  if (!ports) {
    return std::nullopt;
  }
  size_t at = 0;
  for (auto skip = static_cast<size_t>(peripheral); skip; --skip) {
    at = ports->find(',', at);
    if (at == std::string::npos) {
      return std::nullopt;
    }
    ++at;
  }
  return static_cast<uint16_t>(atoi(ports->c_str() + at));
}

// A control connection to a simulated peripheral, a script in tools/bluetooth that tools/run.py
// started and named the port of: a command a line, answered by one line.
class Peripheral {
public:
  explicit Peripheral(uint16_t port) {
    descriptor_ = socket(AF_INET, SOCK_STREAM, 0);
    timeval limit{10, 0};
    setsockopt(descriptor_, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    inet_pton(AF_INET, "10.0.2.2", &address.sin_addr);
    if (connect(descriptor_, reinterpret_cast<sockaddr *>(&address), sizeof(address))) {
      close(descriptor_);
      descriptor_ = -1;
    }
  }
  Peripheral(const Peripheral &) = delete;
  Peripheral &operator=(const Peripheral &) = delete;
  ~Peripheral() {
    if (descriptor_ >= 0) {
      close(descriptor_);
    }
  }

  bool valid() const { return descriptor_ >= 0; }

  std::string ask(const std::string &command) {
    auto line = command + "\n";
    if (send(descriptor_, line.data(), line.size(), 0) != static_cast<ssize_t>(line.size())) {
      return "error send";
    }
    std::string answer;
    char byte = 0;
    while (recv(descriptor_, &byte, 1, 0) == 1 && byte != '\n') {
      answer += byte;
    }
    return answer;
  }

private:
  int descriptor_ = -1;
};

} // namespace desktop::bluetooth_test
