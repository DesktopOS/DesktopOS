/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU video BIOS replay against a register trace
 *   Desktop Drivers
 **********************************************************/
#include "atom.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

// Runs one of a video BIOS's command tables through this driver's interpreter against registers
// replayed from a Linux register trace (tools/capture-display-linux.sh's amdgpu_device_rreg and
// _wreg events), and compares what it writes with what the trace shows amdgpu's own call writing.
// It is how the display's calls were checked before the laptop ran them; see Lighting a connector
// in the README.
//
//   atom-replay IMAGE TRACE FIRST LAST TABLE [PARAMETER...]
//
// IMAGE is the video BIOS (gpu-data/normal/vbios.rom from the capture). TRACE is the trace as text,
// FIRST and LAST lines of it, counted from 1, bound amdgpu's call: every access before FIRST sets
// the registers the table starts from, and in between, each read of a register the trace shows is
// what the table's next read of it gets, so it sees status bits change as amdgpu did. TABLE is the
// command table's index (vbios.h's atom::k*), and each PARAMETER a dword of its parameter space, in
// hex. It prints the table's writes, then whether they match the trace's writes in the window to
// the registers the table wrote, which leaves out other code's writes meanwhile.
using namespace desktop::amdgpu;

namespace {
struct Access {
  bool write;
  uint32_t index;
  uint32_t value;
};

// An amdgpu_device_rreg or _wreg event: "...: amdgpu_device_wreg: 0x15d8, 0x00005628, 0x00000111".
bool parse(const std::string &line, Access &access) {
  for (const auto *event : {"amdgpu_device_rreg: ", "amdgpu_device_wreg: "}) {
    auto at = line.find(event);
    if (at == std::string::npos) {
      continue;
    }
    unsigned device = 0;
    unsigned index = 0;
    unsigned value = 0;
    if (sscanf(line.c_str() + at + strlen(event), "%x, %x, %x", &device, &index, &value) != 3) {
      return false;
    }
    access = {event[14] == 'w', index, value};
    return true;
  }
  return false;
}

struct Bus final : AtomBus {
  std::map<uint32_t, uint32_t> registers;
  std::map<uint32_t, std::deque<uint32_t>> reads;
  std::vector<std::pair<uint32_t, uint32_t>> writes;

  uint32_t read(uint32_t index) override {
    auto &queued = reads[index];
    if (!queued.empty()) {
      registers[index] = queued.front();
      queued.pop_front();
    }
    return registers[index];
  }
  void write(uint32_t index, uint32_t value) override {
    writes.emplace_back(index, value);
    registers[index] = value;
  }
  void delay(uint32_t) override {}
};
} // namespace

int main(int argc, char **argv) {
  if (argc < 6) {
    fprintf(stderr, "usage: %s IMAGE TRACE FIRST LAST TABLE [PARAMETER...]\n", argv[0]);
    return 2;
  }
  std::ifstream rom(argv[1], std::ios::binary);
  std::vector<uint8_t> image((std::istreambuf_iterator<char>(rom)), {});
  std::string error;
  auto bios = AtomBios::parse(std::move(image), error);
  if (!bios) {
    fprintf(stderr, "%s: %s\n", argv[1], error.c_str());
    return 1;
  }

  auto first = strtol(argv[3], nullptr, 10);
  auto last = strtol(argv[4], nullptr, 10);
  Bus bus;
  std::vector<Access> traced;
  std::ifstream trace(argv[2]);
  std::string line;
  for (long number = 1; std::getline(trace, line) && (number <= last); ++number) {
    Access access{};
    if (!parse(line, access)) {
      continue;
    }
    if (number < first) {
      bus.registers[access.index] = access.value;
    } else if (access.write) {
      traced.push_back(access);
    } else {
      bus.reads[access.index].push_back(access.value);
    }
  }

  std::vector<uint32_t> parameters(16);
  for (int index = 6; (index < argc) && (index - 6 < 16); ++index) {
    parameters[static_cast<size_t>(index - 6)] =
        static_cast<uint32_t>(strtoul(argv[index], nullptr, 16));
  }
  if (!bios->execute(bus, static_cast<unsigned>(strtoul(argv[5], nullptr, 10)), parameters,
                     error)) {
    printf("The table failed: %s\n", error.c_str());
  }
  if (!bios->anomaly().empty()) {
    printf("%s\n", bios->anomaly().c_str());
  }

  std::set<uint32_t> touched;
  for (auto [index, value] : bus.writes) {
    printf("%05x %08x\n", index, value);
    touched.insert(index);
  }
  std::vector<std::pair<uint32_t, uint32_t>> expected;
  for (const auto &access : traced) {
    if (touched.count(access.index)) {
      expected.emplace_back(access.index, access.value);
    }
  }
  for (size_t at = 0; at < std::max(expected.size(), bus.writes.size()); ++at) {
    if ((at >= expected.size()) || (at >= bus.writes.size()) || (expected[at] != bus.writes[at])) {
      auto show = [](const std::vector<std::pair<uint32_t, uint32_t>> &writes, size_t at) {
        char text[32] = "nothing";
        if (at < writes.size()) {
          snprintf(text, sizeof(text), "%05x %08x", writes[at].first, writes[at].second);
        }
        return std::string(text);
      };
      printf("Write %zu differs: the table wrote %s, the trace %s.\n", at + 1,
             show(bus.writes, at).c_str(), show(expected, at).c_str());
      return 1;
    }
  }
  printf("The table's %zu writes match the trace's.\n", bus.writes.size());
  return 0;
}
