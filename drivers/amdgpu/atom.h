/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU AtomBIOS interpreter
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright 2006-2007 Advanced Micro Devices, Inc.
 * Copyright 2008 Advanced Micro Devices, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::amdgpu {

// What a command table reaches outside the image: registers by dword index from the start of the
// register BAR, and time. Tables wait by delaying, so delay must really pass.
class AtomBus {
public:
  virtual uint32_t read(uint32_t index) = 0;
  virtual void write(uint32_t index, uint32_t value) = 0;
  virtual void delay(uint32_t microseconds) = 0;

protected:
  ~AtomBus() = default;
};

// The video BIOS's AtomBIOS image: its command tables, byte code the vendor wrote for each chip and
// board to do what the driver cannot know how to, such as power a panel or start a PHY, and its
// data tables, which describe the board. The interpreter is amdgpu's atom.c (MIT licensed), opcode
// for opcode: its argument encoding, its indirect I/O programs and its scratch area, with its
// bounds turned into failures. Registers a table names are dword indexes, as amdgpu's RREG32 takes
// them; the PLL and memory controller spaces read zero and ignore writes, as amdgpu's callbacks do.
class AtomBios {
public:
  // Checks the image's signatures and indexes its indirect I/O programs. Empty, with `error` set,
  // if it is not an AtomBIOS image.
  static std::optional<AtomBios> parse(std::vector<uint8_t> image, std::string &error);

  // A table's place in the image, from the common header every table starts with.
  struct Table {
    uint16_t offset = 0;
    uint16_t size = 0;
    uint8_t format = 0;
    uint8_t content = 0;
  };

  // By index in the master command and data table lists (atomfirmware.h's
  // atom_master_list_of_command_functions_v2_1 and atom_master_list_of_data_tables_v2_1). Empty if
  // the image has none at that index or it lies outside the image.
  std::optional<Table> commandTable(unsigned index) const;
  std::optional<Table> dataTable(unsigned index) const;

  // The image's bytes at `offset`, or an empty span if any of them are outside it.
  std::span<const uint8_t> bytes(size_t offset, size_t size) const;

  // Runs command table `index`. `parameters` is its parameter space, read and written in place, as
  // the table's parameter structure lays it out. False, with `error` set, if the table is missing,
  // runs off the image, addresses parameters or work space it does not have, executes an opcode
  // amdgpu does not implement, or loops on one jump for longer than the stuck limit; whatever it
  // wrote before then stays written.
  bool execute(AtomBus &bus, unsigned index, std::span<uint32_t> parameters, std::string &error);

  // The first thing the last call did that amdgpu would log and carry on from, such as reading a
  // register through an indirect I/O port the image does not define, which reads zero; empty if
  // none.
  const std::string &anomaly() const { return anomaly_; }

  // How long a table may spin on one jump before it is stopped: amdgpu's 20 s unless set.
  void setStuckLimit(std::chrono::milliseconds limit) { stuckLimit_ = limit; }

  // The part number the image names, for logs.
  const std::string &partNumber() const { return partNumber_; }
  size_t size() const { return image_.size(); }

private:
  struct Execution;

  AtomBios() = default;

  uint8_t u8(size_t at) const;
  uint16_t u16(size_t at) const;
  uint32_t u32(size_t at) const;

  bool run(Execution &outer, unsigned index, uint32_t *parameters, unsigned depth);
  uint32_t indirect(AtomBus &bus, size_t base, uint32_t index, uint32_t data, bool &failed);

  std::vector<uint8_t> image_;
  uint16_t commandList_ = 0;
  uint16_t dataList_ = 0;
  // Indirect I/O programs by port, offsets into the image; zero for none.
  std::vector<uint16_t> indirect_;
  std::string partNumber_;
  std::string anomaly_;
  std::chrono::milliseconds stuckLimit_{20000};

  // State the tables share across nested calls, reset before each top-level call, as atom.c's
  // amdgpu_atom_execute_table resets it.
  uint16_t dataBlock_ = 0;
  uint32_t fbBase_ = 0;
  uint32_t divmul_[2] = {};
  uint16_t ioAttributes_ = 0;
  uint16_t registerBlock_ = 0;
  uint8_t shift_ = 0;
  bool equal_ = false;
  bool above_ = false;
  unsigned ioMode_ = 0;
  // What amdgpu sets aside for the tables' FB arguments: the size the image asks the driver for, or
  // 20 KB.
  std::vector<uint32_t> scratch_;
};
} // namespace desktop::amdgpu
