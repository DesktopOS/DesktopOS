// The loader's TFTP client against a simulated server, on the build machine. The server behaves as
// dnsmasq does (src/tftp.c): it acknowledges options, sends a window of blocks for each
// acknowledgement that moves it forward, ignores one that does not, and resends from the last
// acknowledged block when its timer expires. The transport loses chosen datagrams in either
// direction, and a receive with nothing queued is a timeout, during which the server's timer fires.
#include "tftp.h"

#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace desktop::efi::tftp {
namespace {

struct Datagram {
  std::vector<uint8_t> bytes;
};

struct Server {
  // What the server grants and knows.
  std::vector<uint8_t> file;
  bool exists = true;
  bool options = true;
  bool reportsSize = true;
  bool windows = true;
  uint32_t maximumBlockSize = 1468;
  uint32_t maximumWindow = 32;

  // Loss: called with each datagram's sequence number in its direction; true drops it.
  std::function<bool(uint64_t)> dropToClient = [](uint64_t) { return false; };
  std::function<bool(uint64_t)> dropToServer = [](uint64_t) { return false; };
  // Loss of one block however often it is sent.
  std::function<bool(uint32_t)> dropBlock = [](uint32_t) { return false; };

  static constexpr uint16_t kTransferPort = 4000;

  uint32_t blockSize = 512;
  uint32_t window = 1;
  uint32_t lastAcknowledged = 0; // the next block to send from, as dnsmasq's lastack
  uint32_t highestSent = 0;
  uint16_t previousAcknowledgement = 0;
  uint32_t high = 0;
  bool started = false;
  bool finished = false;
  uint64_t toClient = 0;
  uint64_t toServer = 0;
  uint64_t dataSent = 0;
  unsigned requests = 0;
  std::deque<Datagram> queue;

  uint32_t lastBlock() const { return static_cast<uint32_t>(file.size() / blockSize) + 1; }

  void queueDatagram(std::vector<uint8_t> bytes) {
    if (!dropToClient(toClient++)) {
      queue.push_back({std::move(bytes)});
    }
  }

  void sendBlock(uint32_t block) {
    if (dropBlock(block)) {
      ++toClient;
      return;
    }
    std::vector<uint8_t> packet{0, 3, static_cast<uint8_t>(block >> 8),
                                static_cast<uint8_t>(block)};
    auto offset = static_cast<size_t>(block - 1) * blockSize;
    auto end = std::min(offset + blockSize, file.size());
    packet.insert(packet.end(), file.begin() + static_cast<long>(offset),
                  file.begin() + static_cast<long>(end));
    ++dataSent;
    queueDatagram(std::move(packet));
  }

  void sendOptions() {
    std::vector<uint8_t> packet{0, 6};
    auto add = [&](const std::string &text) {
      packet.insert(packet.end(), text.begin(), text.end());
      packet.push_back(0);
    };
    if (reportsSize) {
      add("tsize");
      add(std::to_string(file.size()));
    }
    add("blksize");
    add(std::to_string(blockSize));
    if (windows) {
      add("windowsize");
      add(std::to_string(window));
    }
    queueDatagram(std::move(packet));
  }

  // What dnsmasq does when its retransmit timer fires, or when an acknowledgement moves it forward.
  void transmit() {
    if (finished) {
      return;
    }
    if (!lastAcknowledged) {
      sendOptions();
      return;
    }
    for (uint32_t i = 0; i < window && lastAcknowledged + i <= lastBlock(); ++i) {
      sendBlock(lastAcknowledged + i);
      highestSent = std::max(highestSent, lastAcknowledged + i);
    }
  }

  void receiveRequest(const std::vector<uint8_t> &bytes) {
    if (!exists) {
      queueDatagram({0, 5, 0, 1, 'n', 'o', 0});
      return;
    }
    // A new transfer: the previous one, if any, was abandoned.
    started = true;
    finished = false;
    highestSent = 0;
    previousAcknowledgement = 0;
    high = 0;
    ++requests;
    if (!options) {
      blockSize = 512;
      window = 1;
      lastAcknowledged = 1;
      transmit();
      return;
    }

    // Options follow the name and mode.
    size_t at = 2;
    for (int skip = 0; skip < 2; ++skip) {
      while (bytes[at]) {
        ++at;
      }
      ++at;
    }
    while (at < bytes.size()) {
      std::string option(reinterpret_cast<const char *>(&bytes[at]));
      at += option.size() + 1;
      std::string value(reinterpret_cast<const char *>(&bytes[at]));
      at += value.size() + 1;
      auto number = static_cast<uint32_t>(std::stoul(value));
      if (option == "blksize") {
        blockSize = std::min(number, maximumBlockSize);
      } else if (option == "windowsize" && windows) {
        window = std::min(number, maximumWindow);
      }
    }
    lastAcknowledged = 0;
    transmit();
  }

  void receiveAcknowledgement(uint16_t wire) {
    // dnsmasq's reconstruction of a 32-bit block number from 16 bits.
    if (wire <= 0x4000 && previousAcknowledgement >= 0xc000) {
      ++high;
    } else if (wire >= 0xc000 && previousAcknowledgement <= 0x4000 && high) {
      --high;
    }
    previousAcknowledgement = wire;
    auto block = (high << 16) + wire;

    if (block >= lastAcknowledged && block <= highestSent) {
      if (block == lastBlock()) {
        finished = true;
        return;
      }
      lastAcknowledged = block + 1;
      transmit();
    }
  }

  void fromClient(uint16_t port, const uint8_t *data, size_t size) {
    if (dropToServer(toServer++)) {
      return;
    }
    std::vector<uint8_t> bytes(data, data + size);
    auto opcode = (bytes[0] << 8) | bytes[1];
    if (port == kServerPort && opcode == 1) {
      receiveRequest(bytes);
    } else if (port == kTransferPort && opcode == 4) {
      receiveAcknowledgement(static_cast<uint16_t>((bytes[2] << 8) | bytes[3]));
    }
  }
};

struct Transport {
  Server &server;

  bool send(uint16_t port, const void *data, size_t size) {
    server.fromClient(port, static_cast<const uint8_t *>(data), size);
    return true;
  }

  // Datagrams already sent to the old port never reach the new one.
  void renew() { server.queue.clear(); }

  bool receive(uint16_t &port, void *data, size_t &size) {
    if (server.queue.empty()) {
      server.transmit();
      return false;
    }
    auto datagram = std::move(server.queue.front());
    server.queue.pop_front();
    if (datagram.bytes.size() > size) {
      return false;
    }
    std::memcpy(data, datagram.bytes.data(), datagram.bytes.size());
    size = datagram.bytes.size();
    port = Server::kTransferPort;
    return true;
  }
};

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

std::vector<uint8_t> pattern(size_t size) {
  std::vector<uint8_t> bytes(size);
  for (size_t at = 0; at < size; ++at) {
    bytes[at] = static_cast<uint8_t>((at * 7 + at / 251) & 0xff);
  }
  return bytes;
}

Result run(Server &server, std::vector<uint8_t> &read, Statistics &statistics) {
  Transport transport{server};
  void *contents = nullptr;
  uint64_t size = 0;
  std::vector<uint8_t> storage;
  auto result = tftp::read(
      transport, "RamDisk0.img",
      [&](uint64_t bytes) -> void * {
        // Never empty, since a null return means there was no memory.
        storage.assign(bytes + 1, 0xee);
        return storage.data();
      },
      contents, size, statistics);
  read.assign(storage.begin(), storage.begin() + static_cast<long>(size));
  return result;
}

// `waits` bounds the timeouts: each is a wait for the server's retransmit timer, a second or more
// with dnsmasq, which is what a loss should not cost.
void expectFile(const char *what, Server server, uint32_t blockSize, uint32_t window,
                uint32_t waits = 0) {
  std::vector<uint8_t> read;
  Statistics statistics;
  auto result = run(server, read, statistics);
  bool ok = result == Result::kSuccess && read == server.file &&
            statistics.blockSize == blockSize && statistics.windowSize == window &&
            statistics.timeouts <= waits;
  if (!ok) {
    std::printf("  result %d, %zu of %zu bytes, block %u, window %u, %u timeouts, %u gaps\n",
                static_cast<int>(result), read.size(), server.file.size(), statistics.blockSize,
                statistics.windowSize, statistics.timeouts, statistics.gaps);
  }
  check(ok, what);
}
} // namespace
} // namespace desktop::efi::tftp

int main() {
  using namespace desktop::efi::tftp;

  {
    Server server;
    server.file = pattern(100000);
    expectFile("a file in full windows of full blocks", server, 1468, 16);
  }
  {
    Server server;
    server.file = pattern(1468 * 32);
    expectFile("a file ending on a block boundary, which ends with an empty block", server, 1468,
               16);
  }
  {
    Server server;
    server.file = {};
    expectFile("an empty file", server, 1468, 16);
  }
  {
    Server server;
    server.windows = false;
    server.file = pattern(50000);
    expectFile("a server without windows sends one block per acknowledgement", server, 1468, 1);
  }
  {
    Server server;
    server.maximumBlockSize = 512;
    server.maximumWindow = 4;
    server.file = pattern(50000);
    expectFile("smaller blocks and windows than asked for", server, 512, 4);
  }
  {
    // More than 65535 blocks, so the block number wraps on the wire.
    Server server;
    server.maximumBlockSize = 8;
    server.file = pattern(size_t{8} * 70000 + 3);
    expectFile("block numbers wrapping past 65535", server, 8, 16);
  }
  {
    Server server;
    server.file = pattern(200000);
    server.dropToClient = [](uint64_t sequence) { return sequence % 37 == 5; };
    expectFile("blocks lost in the middle of windows", server, 1468, 16);
  }
  {
    // Block 1, which no earlier window repeats: the transfer is requested again rather than left
    // to the server's timer.
    Server server;
    server.file = pattern(100000);
    server.dropToClient = [](uint64_t sequence) { return sequence == 1; };
    std::vector<uint8_t> read;
    Statistics statistics;
    auto result = run(server, read, statistics);
    check(result == Result::kSuccess && read == server.file && statistics.timeouts == 0 &&
              statistics.restarts == 1 && server.requests == 2,
          "the first block lost, and the file requested again");
  }
  {
    // The first data datagram of each window is 1, 17, 33, ...; the option acknowledgement is
    // datagram zero. Every window after the first starts with a block the client already has.
    Server server;
    server.file = pattern(400000);
    server.dropToClient = [](uint64_t sequence) { return sequence % 16 == 1 && sequence > 16; };
    expectFile("the first block of every later window lost", server, 1468, 16);
  }
  {
    // The laptop's pattern: now and then, the block that arrives while the client is sending an
    // acknowledgement.
    Server server;
    server.file = pattern(2000000);
    server.dropToClient = [](uint64_t sequence) { return sequence % 16 == 1 && sequence % 7 == 3; };
    expectFile("the first block of some windows lost, without waiting", server, 1468, 16);
  }
  {
    Server server;
    server.file = pattern(200000);
    server.dropToClient = [](uint64_t sequence) { return sequence % 16 == 0 && sequence; };
    expectFile("the last block of a window lost", server, 1468, 16);
  }
  {
    Server server;
    server.file = pattern(200000);
    server.dropToServer = [](uint64_t sequence) { return sequence % 5 == 2; };
    // A lost acknowledgement leaves both sides waiting, which only a timer ends.
    expectFile("acknowledgements lost", server, 1468, 16, UINT32_MAX);
  }
  {
    Server server;
    server.file = pattern(20000);
    server.dropToClient = [](uint64_t sequence) { return sequence == 0; };
    server.dropToServer = [](uint64_t sequence) { return sequence == 0 || sequence == 2; };
    expectFile("the request, the option acknowledgement and its acknowledgement lost", server, 1468,
               16, 3);
  }
  {
    Server server;
    server.exists = false;
    std::vector<uint8_t> read;
    Statistics statistics;
    check(run(server, read, statistics) == Result::kNotFound, "a missing file");
  }
  {
    Server server;
    server.options = false;
    server.file = pattern(1000);
    std::vector<uint8_t> read;
    Statistics statistics;
    check(run(server, read, statistics) == Result::kUnsupported,
          "a server that ignores options is left to another client");
  }
  {
    Server server;
    server.reportsSize = false;
    server.file = pattern(1000);
    std::vector<uint8_t> read;
    Statistics statistics;
    check(run(server, read, statistics) == Result::kUnsupported,
          "a server that will not say a file's size is left to another client");
  }
  {
    // Every resend of one block is lost, and the blocks after it keep arriving.
    Server server;
    server.file = pattern(100000);
    server.dropBlock = [](uint32_t block) { return block == 20; };
    std::vector<uint8_t> read;
    Statistics statistics;
    check(run(server, read, statistics) == Result::kFailed,
          "a block that never arrives ends the transfer");
  }
  {
    Server server;
    server.file = pattern(1000);
    server.dropToClient = [](uint64_t) { return true; };
    std::vector<uint8_t> read;
    Statistics statistics;
    check(run(server, read, statistics) == Result::kFailed, "a server that never answers");
  }

  if (failures) {
    std::printf("%d TFTP check(s) failed.\n", failures);
    return 1;
  }

  std::printf("All TFTP checks passed.\n");
  return 0;
}
