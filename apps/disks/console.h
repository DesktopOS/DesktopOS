/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the disk utilities print
 *   Desktop System Utilities
 **********************************************************/
#pragma once
#include "../../library/setup/disks.h"
#include "../../library/setup/report.h"

#include <functional>
#include <string>

// How sysinstall, mkdesktopfs and fsck print what the setup library tells them. See
// library/setup/README.md.
namespace desktop::disks {

// Prints problems to standard error after the program's name, and steps and progress, every tenth,
// to standard output, indented under the line the program printed before them.
class Console : public setup::Report {
public:
  // `advice` gives what the program adds to a problem, such as the option that gets past it. It
  // follows the text, which has no final period.
  using Advice = std::function<std::string(setup::Problem)>;
  explicit Console(const char *program, Advice advice = {})
      : program_(program), advice_(std::move(advice)) {}

  void problem(setup::Problem kind, const std::string &text) override;
  void step(const std::string &text) override;
  void progress(setup::Stage stage, const std::string &name, uint64_t done,
                uint64_t total) override;

private:
  const char *program_;
  Advice advice_;
  setup::Stage stage_ = setup::Stage::kFetching;
  std::string name_;
  unsigned reported_ = 0;
};

// Prints a table of the partitions and what they hold. `roles` adds a program's own notes to a
// partition's line, each written as " [note]".
void printPartitions(const setup::Survey &survey,
                     const std::function<std::string(const setup::Partition &)> &roles = {});
} // namespace desktop::disks
