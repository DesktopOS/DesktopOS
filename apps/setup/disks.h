/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Setup's Disks page
 *   Desktop Applications
 **********************************************************/
#pragma once
#include "../../library/setup/format.h"
#include "page.h"
#include "worker.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <ui/commands.h>
#include <ui/controls.h>
#include <vector>

namespace desktop::setup::app {

// The machine's disks, each with its partitions and free space beneath it, and what can be done to
// the one selected. See apps/setup/README.md#disks.
class DisksPage {
public:
  explicit DisksPage(Frame &frame) : frame_(frame) {}

  void surveyed(Found found);
  ui::Element view();
  void dialogs(ui::Element &root);
  void addCommands(std::vector<ui::Command> &commands);

private:
  struct Row {
    ui::TableRow shown;
    std::string disk;

    // The partition it is, or the first block of the free space it is. Neither for a disk.
    std::string partition;
    std::optional<uint64_t> space;
  };

  enum class Asking {
    kNothing,
    kCreate,
    kFormat,
    kLabel,
    kRename,
    kGrow,
    kDelete,
    kTable,
  };

  void arrange();
  void remember();
  const Row *chosen() const;
  const Disk *disk() const;
  const Partition *partition() const;

  // What can be done to what is selected, now.
  bool can(Asking what) const;
  bool canMark() const;

  void ask(Asking what);
  void mark();
  void submit();
  void dismiss();
  void perform(std::string doing, Worker::Operation operation);

  void create();
  void format();
  bool volumeAsked(Kind kind, NewVolume &into);
  ui::Action act(std::function<void()> run);
  std::vector<ui::Element> volumeFields(Kind kind);
  std::vector<ui::Element> menu();

  Frame &frame_;
  Found found_;
  std::vector<Row> rows_;
  std::set<std::string> closed_;
  std::string identity_;
  ui::State<std::optional<size_t>> selected_{std::optional<size_t>()};
  ui::State<ui::TableWidths> widths_{ui::TableWidths()};

  // The question being asked, about what was selected when it was, and why its answer will not do.
  Asking asking_ = Asking::kNothing;
  Row subject_;
  std::string wrong_;
  ui::State<std::string> purpose_{std::string()};
  ui::State<std::string> kind_{std::string()};
  ui::State<std::string> size_{std::string()};
  ui::State<std::string> name_{std::string()};
  ui::State<bool> user_{false};
  ui::State<bool> encrypt_{false};
  ui::State<std::string> password_{std::string()};
  ui::State<std::string> again_{std::string()};
};
} // namespace desktop::setup::app
