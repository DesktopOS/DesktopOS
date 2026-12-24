/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   TPM driver
 *   Desktop Drivers
 **********************************************************/
#include "interface.h"

#include <acpi.capnp.h>
#include <base/log.h>
#include <stdio.h>
#include <string.h>

// The Command Response Buffer interface: a firmware TPM's, such as Intel's PTT, and QEMU's tpm-crb.
namespace desktop::tpm {
namespace {

// Locality 0's registers.
constexpr size_t kLocalityState = 0x00;
constexpr size_t kLocalityControl = 0x08;
constexpr size_t kLocalityStatus = 0x0c;
constexpr size_t kInterfaceId = 0x30;
constexpr size_t kInterfaceIdHigh = 0x34;

// The control area, which the firmware's TPM2 table points at.
constexpr size_t kControlArea = 0x40;
constexpr size_t kControlRequest = 0x40;
constexpr size_t kControlStatus = 0x44;
constexpr size_t kControlCancel = 0x48;
constexpr size_t kControlStart = 0x4c;
constexpr size_t kCommandSize = 0x58;
constexpr size_t kCommandLow = 0x5c;
constexpr size_t kCommandHigh = 0x60;
constexpr size_t kResponseSize = 0x64;
constexpr size_t kResponseLow = 0x68;
constexpr size_t kResponseHigh = 0x6c;
constexpr size_t kRegistersEnd = 0x70;

// TPM_LOC_STATE and TPM_LOC_CTRL.
constexpr uint32_t kLocalityValid = 0x80;
constexpr uint32_t kLocalityAssigned = 0x02;
constexpr uint32_t kRequestAccess = 0x01;
constexpr uint32_t kRelinquish = 0x02;

// TPM_CRB_CTRL_REQ, whose bits the TPM clears once it has done as asked, TPM_CRB_CTRL_STS,
// TPM_CRB_CTRL_CANCEL and TPM_CRB_CTRL_START, which the TPM clears once the response is there.
constexpr uint32_t kCommandReady = 0x01;
constexpr uint32_t kGoIdle = 0x02;
constexpr uint32_t kStatusError = 0x01;
constexpr uint32_t kStatusIdle = 0x02;
constexpr uint32_t kCancel = 0x01;
constexpr uint32_t kStart = 0x01;

// TPM_INTERFACE_ID's low four bits: 1 for the CRB.
constexpr uint32_t kInterfaceTypeMask = 0xf;
constexpr uint32_t kInterfaceCrb = 1;

// What a TPM answers a command whose tag is not one: TPM_RC_BAD_TAG.
constexpr uint32_t kBadTag = 0x01e;

// The TPM device's start method, as the TCG ACPI specification defines it: revision 1, function 1,
// which returns zero once the TPM has the command.
constexpr const char *kStartMethod = "6bbf6cab-5463-4714-b7cd-f0203c0368d4";

class Crb : public Interface {
public:
  Crb(base::Executor &executor, std::string name, Registers registers, uint64_t controlArea,
      std::unique_ptr<FirmwareStart> firmware)
      : Interface(executor, std::move(name), registers), controlArea_(controlArea),
        firmware_(std::move(firmware)) {}

  base::Async<bool> open() override {
    if (controlArea_ && (controlArea_ != registers_.address + kControlArea)) {
      base::logWarning("Declining %s: its control area, at %#llx, is not with its registers, at "
                       "%#llx.",
                       name_.c_str(), static_cast<unsigned long long>(controlArea_),
                       static_cast<unsigned long long>(registers_.address));
      co_return false;
    }
    if (!firmware_ && (registers_.read32(kLocalityState) == ~0u)) {
      base::logInfo("Declining %s: no TPM answers there.", name_.c_str());
      co_return false;
    }

    // Ready before anything else is read: an idle TPM need not keep its registers, and Intel's PTT
    // does not always.
    auto opened = false;
    if (co_await claim() == SystemCallError::kSuccess) {
      auto low = registers_.read32(kInterfaceId);
      auto high = registers_.read32(kInterfaceIdHigh);
      identity_ = {.vendor = static_cast<uint16_t>(high),
                   .device = static_cast<uint16_t>(high >> 16),
                   .revision = static_cast<uint8_t>(low >> 24)};
      opened = find("command", kCommandLow, kCommandHigh, kCommandSize, command_) &&
               find("response", kResponseLow, kResponseHigh, kResponseSize, response_);
    }
    co_await release();
    co_return opened;
  }

  // The PTP's order: the locality, cmdReady, the command in its buffer, Start, the response once
  // the TPM clears Start, then goIdle, which lets a firmware TPM's processor sleep, and the
  // locality given back.
  base::Async<SystemCallError> exchange(const std::vector<uint8_t> &command,
                                        std::vector<uint8_t> &response) override {
    response.clear();
    if (command.size() > command_.size) {
      co_return SystemCallError::kInvalid;
    }
    auto status = co_await claim();
    if (status == SystemCallError::kSuccess) {
      status = co_await run(command, response);
    }
    co_await release();
    co_return status;
  }

  const char *kind() const override {
    return firmware_ ? "command response buffer, started by ACPI" : "command response buffer";
  }

private:
  // A buffer: where it is among the registers, and its size, a whole number of words.
  struct Buffer {
    size_t offset = 0;
    size_t size = 0;
  };

  // The buffer three registers describe, cut to the part of it among the TPM's registers. False,
  // having said so, for one that is not among them.
  bool find(const char *which, size_t low, size_t high, size_t size, Buffer &into) {
    auto address = (static_cast<uint64_t>(registers_.read32(high)) << 32) | registers_.read32(low);
    auto length = registers_.read32(size);
    if ((address < registers_.address + kRegistersEnd) || (address & 3) ||
        (address - registers_.address >= registers_.size)) {
      base::logWarning("Declining %s: its %s buffer, %u bytes at %#llx, is not with its registers, "
                       "at %#llx.",
                       name_.c_str(), which, length, static_cast<unsigned long long>(address),
                       static_cast<unsigned long long>(registers_.address));
      return false;
    }
    into.offset = static_cast<size_t>(address - registers_.address);
    into.size = std::min<size_t>(length, registers_.size - into.offset) & ~size_t{3};
    if (into.size < kHeader) {
      base::logWarning("Declining %s: its %s buffer is of %u bytes.", name_.c_str(), which, length);
      return false;
    }
    return true;
  }

  // Takes locality 0 and has the TPM ready for a command. A TPM the firmware starts has neither
  // step. The status has to say the TPM left idle as well as the request being clear, since a TPM
  // that ignored the request reads as clear too.
  base::Async<SystemCallError> claim() {
    if (firmware_) {
      co_return SystemCallError::kSuccess;
    }
    registers_.write32(kLocalityControl, kRequestAccess);
    constexpr auto kGiven = kLocalityValid | kLocalityAssigned;
    if (!co_await wait(kLocalityState, kGiven, kGiven, kLocalityTimeout)) {
      base::logWarning("%s did not give locality 0 (%s).", name_.c_str(), state().c_str());
      co_return SystemCallError::kTimedOut;
    }
    if (!co_await request(kCommandReady, 0)) {
      base::logWarning("%s did not become ready for a command (%s).", name_.c_str(),
                       state().c_str());
      co_return SystemCallError::kTimedOut;
    }
    co_return SystemCallError::kSuccess;
  }

  // Lets the TPM go idle and gives locality 0 back, waiting until the TPM has taken it. Otherwise
  // the next claim can find the locality still assigned from this one, and lose what it writes, the
  // whole command or the start of it, to a TPM that only then acts on the relinquish.
  base::Async<bool> release() {
    if (firmware_) {
      co_return true;
    }
    auto idle = co_await request(kGoIdle, kStatusIdle);
    if (!idle) {
      base::logWarning("%s did not go idle (%s).", name_.c_str(), state().c_str());
    }
    registers_.write32(kLocalityControl, kRelinquish);
    auto given = co_await wait(kLocalityState, kLocalityValid | kLocalityAssigned, kLocalityValid,
                               kLocalityTimeout);
    if (!given) {
      base::logWarning("%s did not take locality 0 back (%s).", name_.c_str(), state().c_str());
    }
    co_return idle &&given;
  }

  // Asks for cmdReady or goIdle, and waits until the TPM has done it: the request clear, and the
  // status's tpmIdle as `idle` has it.
  base::Async<bool> request(uint32_t what, uint32_t idle) {
    registers_.write32(kControlRequest, what);
    co_return co_await poll(
        [this, what, idle] {
          return !(registers_.read32(kControlRequest) & what) &&
                 ((registers_.read32(kControlStatus) & kStatusIdle) == idle);
        },
        kReadyTimeout);
  }

  // The registers that say where the TPM is in the protocol, for the log.
  std::string state() const {
    char text[112];
    snprintf(text, sizeof(text), "locality %#x, granted %#x, request %#x, status %#x, start %#x",
             registers_.read32(kLocalityState), registers_.read32(kLocalityStatus),
             registers_.read32(kControlRequest), registers_.read32(kControlStatus),
             registers_.read32(kControlStart));
    return text;
  }

  base::Async<SystemCallError> run(const std::vector<uint8_t> &command,
                                   std::vector<uint8_t> &response) {
    registers_.write32(kControlCancel, 0);

    // Whole words, the last padded with zeros, since a firmware TPM's buffer need not take
    // narrower or unaligned accesses.
    for (size_t at = 0; at < command.size(); at += 4) {
      uint32_t word = 0;
      memcpy(&word, command.data() + at, std::min<size_t>(4, command.size() - at));
      registers_.write32(command_.offset + at, word);
    }

    // Start is set where the firmware starts the command too, since its clearing is what says the
    // response is there.
    registers_.write32(kControlStart, kStart);
    if (firmware_ && !co_await firmware_->start()) {
      base::logWarning("The firmware did not start %s's command.", name_.c_str());
      co_return SystemCallError::kUnexpected;
    }
    if (!co_await wait(kControlStart, kStart, 0, kCommandTimeout)) {
      base::logWarning("%s did not answer a command in time (%s).", name_.c_str(), state().c_str());
      co_await cancel();
      co_return SystemCallError::kTimedOut;
    }
    if (registers_.read32(kControlStatus) & kStatusError) {
      base::logWarning("%s says it has failed (%s).", name_.c_str(), state().c_str());
      co_return SystemCallError::kUnexpected;
    }

    read(response, kHeader);
    auto size = get32(response.data() + 2);
    if ((size < kHeader) || (size > std::min(response_.size, kMaxMessage))) {
      base::logWarning("%s answered command %#x with a response of %u bytes (%s).", name_.c_str(),
                       get32(command.data() + 6), size, state().c_str());
      response.clear();
      co_return SystemCallError::kUnexpected;
    }
    read(response, size);

    // Every caller's commands have one, so the TPM did not get the command as it was written.
    if (get32(response.data() + 6) == kBadTag) {
      base::logWarning("%s found no tag on command %#x, of %zu bytes (%s).", name_.c_str(),
                       get32(command.data() + 6), command.size(), state().c_str());
    }
    co_return SystemCallError::kSuccess;
  }

  // The first `size` bytes of the response, in whole words.
  void read(std::vector<uint8_t> &into, size_t size) {
    into.resize(size);
    for (size_t at = 0; at < size; at += 4) {
      auto word = registers_.read32(response_.offset + at);
      memcpy(into.data() + at, &word, std::min<size_t>(4, size - at));
    }
  }

  // Has the TPM give up a command, which it answers with TPM_RC_CANCELED, unread.
  base::Async<bool> cancel() {
    registers_.write32(kControlCancel, kCancel);
    auto started = !firmware_ || co_await firmware_->start();
    auto given = started && co_await wait(kControlStart, kStart, 0, kReadyTimeout);
    registers_.write32(kControlCancel, 0);
    co_return given;
  }

  uint64_t controlArea_;
  std::unique_ptr<FirmwareStart> firmware_;
  Buffer command_;
  Buffer response_;
};
} // namespace

base::Async<bool> FirmwareStart::start() {
  auto request = acpi_.deviceSpecificRequest();
  request.setDevice(device_.c_str());
  request.setUuid(kStartMethod);
  request.setRevision(1);
  request.setFunction(1);
  auto answer = co_await request.send();
  co_return answer.ok() && answer.results().getResult().isInteger() &&
      !answer.results().getResult().getInteger();
}

std::unique_ptr<Interface> makeCrb(base::Executor &executor, std::string name, Registers registers,
                                   uint64_t controlArea, std::unique_ptr<FirmwareStart> firmware) {
  return std::make_unique<Crb>(executor, std::move(name), registers, controlArea,
                               std::move(firmware));
}

bool saysCrb(const Registers &registers) {
  return (registers.read32(kInterfaceId) & kInterfaceTypeMask) == kInterfaceCrb;
}
} // namespace desktop::tpm
