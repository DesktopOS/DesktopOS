/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Setup's Disks page
 *   Desktop Applications
 **********************************************************/
#include "disks.h"
#include "../../library/setup/install.h"
#include "../../library/setup/partition.h"
#include "../../library/setup/prepare.h"

#include <algorithm>
#include <memory>
#include <string_view>
#include <utility>

namespace desktop::setup::app {
namespace {

// What a new partition is for, in the order they are offered.
constexpr const char *kFiles = "Files";
constexpr const char *kShared = "Files, shared with other systems";
constexpr const char *kSystem = "DesktopOS system";
constexpr const char *kBoot = "EFI system partition";

constexpr const char *kDesktopFormat = "desktopfs";
constexpr const char *kFatFormat = "FAT32";

constexpr float kDialogWidth = 400;

Kind kindOf(const std::string &format) {
  return (format == kFatFormat) ? Kind::kFat : Kind::kDesktop;
}

// What recognize() found, without its article.
std::string withoutArticle(std::string text) {
  for (const char *article : {"an ", "a "}) {
    if (text.starts_with(article)) {
      return text.substr(std::string_view(article).size());
    }
  }
  return text;
}

std::string quoted(const std::string &text) { return "\u201c" + text + "\u201d"; }

std::string usesOf(const Survey &survey, const Partition &partition) {
  std::string uses;
  auto add = [&](const char *use) { uses += (uses.empty() ? "" : ", ") + std::string(use); };
  if (survey.system && (partition.name == survey.system->source)) {
    add("Running system");
  } else if (isSlot(partition)) {
    add("System");
  }
  if (survey.user && (partition.name == survey.user->source)) {
    add("Your files");
  } else if (partition.mount && partition.mount->userVolume) {
    add("User volume");
  }
  if (partition.gpt && (partition.typeGuid == kEfiPartitionType)) {
    add("Boot files");
  }
  // The type is worth saying only of what this system does not use.
  return (uses.empty() && !partition.mount) ? typeName(partition.typeGuid) : uses;
}

bool needed(const Survey &survey, const Partition &partition) {
  return (survey.system && (partition.name == survey.system->source)) ||
         (survey.user && (partition.name == survey.user->source));
}

// Whether a partition's label is asked for as a user name: its volume is marked as a user volume or
// is /User's, and so names the person using the system (services/storage.md#the-user-name).
bool namesUser(const Survey &survey, const Partition &partition) {
  return partition.mount && !isFat(*partition.mount) &&
         (partition.mount->userVolume || (survey.user && (partition.name == survey.user->source)));
}
} // namespace

// ---- The table ----

void DisksPage::surveyed(Found found) {
  found_ = std::move(found);
  arrange();
}

// The rows, with the selection kept on what it was on.
void DisksPage::arrange() {
  rows_.clear();
  if (!found_) {
    return;
  }
  const auto &survey = found_->survey;
  for (const auto &disk : survey.disks) {
    auto held = found_->held.find(disk.name);
    Row row;
    row.disk = disk.name;
    row.shown.identity = disk.name;
    row.shown.cells = {titleOf(disk),
                       sizeText(disk.bytes()),
                       (disk.scheme == ::Scheme::GPT)   ? "GPT"
                       : (disk.scheme == ::Scheme::MBR) ? "MBR"
                                                        : "",
                       (held != found_->held.end())      ? capitalized(held->second)
                       : (disk.scheme == ::Scheme::NONE) ? "Blank"
                                                         : "",
                       "",
                       disk.name};
    auto partitions = partitionsOf(survey, disk);
    auto spaces = freeSpace(survey, disk);
    auto open = !closed_.contains(disk.name);
    if (!partitions.empty() || !spaces.empty()) {
      row.shown.disclosure = open ? ui::Disclosure::Open : ui::Disclosure::Closed;
    }
    rows_.push_back(std::move(row));
    if (!open) {
      continue;
    }

    size_t next = 0;
    auto addSpaces = [&](uint64_t until) {
      for (; (next < spaces.size()) && (spaces[next].first < until); ++next) {
        Row space;
        space.disk = disk.name;
        space.space = spaces[next].first;
        space.shown.identity = disk.name + " " + std::to_string(spaces[next].first);
        space.shown.depth = 1;
        space.shown.cells = {
            "Free space", sizeText(spaces[next].count * disk.blockSize), "", "", "", ""};
        rows_.push_back(std::move(space));
      }
    };
    for (const auto *partition : partitions) {
      addSpaces(partition->firstBlock);
      Row line;
      line.disk = disk.name;
      line.partition = partition->name;
      // By where it is, which stays when formatting gives it another name in the partition layer.
      line.shown.identity = disk.name + " " + std::to_string(partition->firstBlock);
      line.shown.depth = 1;
      auto what = found_->held.find(partition->name);
      line.shown.cells = {titleOf(*partition),
                          sizeText(partition->bytes()),
                          partition->mount               ? partition->mount->format
                          : (what != found_->held.end()) ? withoutArticle(what->second)
                                                         : std::string(),
                          usesOf(survey, *partition),
                          partition->mount ? partition->mount->target : std::string(),
                          partition->name};
      rows_.push_back(std::move(line));
    }
    addSpaces(UINT64_MAX);
  }

  std::optional<size_t> selected;
  for (size_t index = 0; index < rows_.size(); ++index) {
    if (rows_[index].shown.identity == identity_) {
      selected = index;
    }
  }
  selected_.set(selected);
}

void DisksPage::remember() {
  const auto *row = chosen();
  identity_ = row ? row->shown.identity : std::string();
}

const DisksPage::Row *DisksPage::chosen() const {
  auto index = selected_.get();
  return (index && (*index < rows_.size())) ? &rows_[*index] : nullptr;
}

const Disk *DisksPage::disk() const {
  const auto *row = chosen();
  return row ? findDisk(found_->survey, row->disk) : nullptr;
}

const Partition *DisksPage::partition() const {
  const auto *row = chosen();
  return (row && !row->partition.empty()) ? find(found_->survey, row->partition) : nullptr;
}

ui::Action DisksPage::act(std::function<void()> run) { return {frame_.lifetime(), std::move(run)}; }

ui::Element DisksPage::view() {
  ui::Table table;
  table.columns = {
      {"name", "Name", ui::fill(3)},       {"size", "Size", ui::fixed(76), true, true},
      {"format", "Format", ui::fixed(84)}, {"use", "Used for", ui::fill(3)},
      {"folder", "Folder", ui::fill(3)},   {"device", "Device", ui::fixed(72)},
  };
  table.count = rows_.size();
  table.row = [this](size_t index) {
    return (index < rows_.size()) ? rows_[index].shown : ui::TableRow{};
  };
  table.selected = selected_.bind();
  table.widths = widths_.bind();
  table.contents = "disks";
  table.outline = true;
  table.disclose = [this](size_t index, bool open) {
    if (index >= rows_.size()) {
      return;
    }
    if (open) {
      closed_.erase(rows_[index].disk);
    } else {
      closed_.insert(rows_[index].disk);
    }
    arrange();
    frame_.changed();
  };
  table.selectionChanged = act([this] { remember(); });
  table.menu = [this](std::optional<size_t>) { return menu(); };
  auto element = ui::table("disks", std::move(table));
  element.height = ui::fill();

  auto add = [this](const char *key, const char *title, Asking what, const char *tooltip) {
    auto made = ui::button(key, title, act([this, what] { ask(what); }), can(what));
    made.tooltip = tooltip;
    return made;
  };
  auto page = ui::column(
      "page",
      {std::move(element),
       ui::row("actions",
               {add("create", "New Partition\u2026", Asking::kCreate,
                    "Creates a partition in the selected free space, or the largest on the disk."),
                add("format", "Format\u2026", Asking::kFormat,
                    "Replaces the partition's contents with an empty volume."),
                add("label", "Label\u2026", Asking::kLabel, "Renames the volume in the partition."),
                add("grow", "Grow\u2026", Asking::kGrow,
                    "Extends the partition into the free space after it."),
                add("delete", "Delete\u2026", Asking::kDelete,
                    "Deletes the partition and its contents."),
                ui::spacer("gap"),
                add("erase", "Erase Disk\u2026", Asking::kTable,
                    "Deletes every partition and writes an empty partition table.")})},
      {.gap = 8});
  page.height = ui::fill();
  return page;
}

std::vector<ui::Element> DisksPage::menu() {
  auto item = [this](const char *key, const char *title, Asking what) {
    return ui::menuItem(key, title, act([this, what] { ask(what); }), can(what));
  };
  const auto *row = chosen();
  if (!row) {
    return {};
  }
  if (!partition()) {
    std::vector<ui::Element> items{item("create", "New Partition\u2026", Asking::kCreate)};
    if (!row->space) {
      items.push_back(item("erase", "Erase Disk\u2026", Asking::kTable));
    }
    return items;
  }
  auto marked = partition()->mount && partition()->mount->userVolume;
  return {item("format", "Format\u2026", Asking::kFormat),
          item("label", "Label\u2026", Asking::kLabel),
          item("rename", "Rename Partition\u2026", Asking::kRename),
          item("grow", "Grow\u2026", Asking::kGrow),
          ui::menuItem("user", "User Volume", act([this] { mark(); }), canMark(),
                       marked ? ui::MenuMark::Check : ui::MenuMark::None),
          ui::separator("rule"),
          item("delete", "Delete\u2026", Asking::kDelete)};
}

void DisksPage::addCommands(std::vector<ui::Command> &commands) {
  auto add = [&](const char *id, const char *title, Asking what, std::vector<std::string> keywords,
                 const char *keys = "") {
    commands.push_back({.id = id,
                        .title = title,
                        .separated = what == Asking::kCreate,
                        .keywords = std::move(keywords),
                        .chord = ui::Chord::parse(keys).value_or(ui::Chord()),
                        .enabled = can(what),
                        .run = [this, what] { ask(what); }});
  };
  add("new-partition", "New Partition\u2026", Asking::kCreate, {"create", "make"}, "Ctrl+N");
  add("format", "Format\u2026", Asking::kFormat, {"erase", "desktopfs", "fat", "fat32"});
  add("label", "Label\u2026", Asking::kLabel, {"name", "rename", "volume"}, "F2");
  add("rename-partition", "Rename Partition\u2026", Asking::kRename, {"name", "gpt"});
  add("grow", "Grow\u2026", Asking::kGrow, {"resize", "extend", "expand"});
  add("delete", "Delete Partition\u2026", Asking::kDelete, {"remove"}, "Delete");
  const auto *partition = this->partition();
  commands.push_back({.id = "user-volume",
                      .title = "User Volume",
                      .keywords = {"mark", "home", "files"},
                      .enabled = canMark(),
                      .checked = partition && partition->mount && partition->mount->userVolume,
                      .run = [this] { mark(); }});
  add("erase-disk", "Erase Disk\u2026", Asking::kTable, {"partition table", "initialize", "gpt"});
}

// ---- What can be done ----

bool DisksPage::can(Asking what) const {
  const auto *disk = this->disk();
  if (frame_.busy() || !disk || disk->readOnly || (disk->medium == ::Medium::MEMORY)) {
    return false;
  }
  const auto &survey = found_->survey;
  const auto *partition = this->partition();
  switch (what) {
  case Asking::kCreate:
    return !disk->apple && !partition && !freeSpace(survey, *disk).empty();
  case Asking::kTable: {
    auto partitions = partitionsOf(survey, *disk);
    return !disk->apple && !partition && !chosen()->space && disk->endUsable &&
           std::none_of(partitions.begin(), partitions.end(),
                        [&](const Partition *each) { return needed(survey, *each); });
  }
  case Asking::kFormat:
    return partition && !partition->readOnly && !needed(survey, *partition);
  case Asking::kLabel:
    return partition && partition->mount && partition->mount->seal.empty() &&
           (!partition->mount->readOnly || isFat(*partition->mount));
  case Asking::kRename:
    return !disk->apple && partition && partition->gpt;
  case Asking::kGrow:
    return !disk->apple && partition && partition->gpt &&
           (reach(survey, *partition) > partition->blockCount);
  case Asking::kDelete:
    return !disk->apple && partition && partition->gpt && !needed(survey, *partition);
  case Asking::kNothing:
    break;
  }
  return false;
}

bool DisksPage::canMark() const {
  const auto *partition = this->partition();
  return !frame_.busy() && partition && partition->mount && !partition->mount->readOnly &&
         partition->mount->seal.empty() && !isFat(*partition->mount);
}

// ---- Asking ----

void DisksPage::ask(Asking what) {
  if (!can(what)) {
    return;
  }
  asking_ = what;
  subject_ = *chosen();
  wrong_.clear();
  purpose_.set(kFiles);
  kind_.set(kDesktopFormat);
  size_.set("");
  name_.set("");
  volume_.clear();
  if (const auto *partition = this->partition()) {
    if (what == Asking::kRename) {
      name_.set(partition->label);
    } else if (partition->mount) {
      name_.set(partition->mount->label);
      volume_.label.set(partition->mount->label);
      kind_.set(isFat(*partition->mount) ? kFatFormat : kDesktopFormat);
    } else if (partition->gpt && ((partition->typeGuid == typeOf(Use::kFat)) ||
                                  (partition->typeGuid == typeOf(Use::kEfi)))) {
      kind_.set(kFatFormat);
    }
  }
  frame_.changed();
}

void DisksPage::dismiss() {
  asking_ = Asking::kNothing;
  volume_.clear();
  frame_.changed();
}

void DisksPage::dialogs(ui::Element &root) {
  if (asking_ == Asking::kNothing) {
    return;
  }
  const auto &survey = found_->survey;
  const auto *partition = subject_.partition.empty() ? nullptr : find(survey, subject_.partition);
  const auto *disk = findDisk(survey, subject_.disk);

  // What it was about has gone, as a stick pulled out has.
  if (!disk || (!subject_.partition.empty() && !partition)) {
    asking_ = Asking::kNothing;
    return;
  }

  std::string title, verb;
  Sheet sheet(frame_.fonts(), kDialogWidth);
  std::vector<ui::Element> rows;

  // Whether what it does cannot be undone, when Enter does not do it.
  auto destroys = false;
  auto sizeRow = [&](const std::string &hint) {
    auto field = ui::field("text", hint, size_.bind(), {.compact = true, .maxLength = 16});
    field.tooltip = "Such as 512 MB or 100 GB.";
    rows.push_back(ui::labelled("size", ui::label("caption", "Size"), {std::move(field)}));
  };
  auto deleted = [&] {
    auto held = found_->held.find(subject_.partition);
    auto what = joined(
        holdings(survey, *partition, (held != found_->held.end()) ? held->second : std::string()));
    return what.empty() ? std::string() : " It " + what + ".";
  };

  switch (asking_) {
  case Asking::kCreate: {
    title = "New Partition";
    verb = "Create";
    rows.push_back(
        ui::labelled("purpose", ui::label("caption", "For"),
                     {ui::comboBox("choice", {kFiles, kShared, kSystem, kBoot}, purpose_.bind(),
                                   act([this] { frame_.changed(); }))}));
    auto purpose = purpose_.get();
    sizeRow((purpose == kSystem) ? sizeText(kSlotBytes)
            : (purpose == kBoot) ? sizeText(kEfiBytes)
                                 : "All of it");
    if ((purpose == kFiles) || (purpose == kShared)) {
      for (auto &row : volume_.rows((purpose == kShared) ? Kind::kFat : Kind::kDesktop, true)) {
        rows.push_back(std::move(row));
      }
    }
    break;
  }
  case Asking::kFormat:
    title = "Format " + titleOf(*partition);
    verb = "Format";
    destroys = true;
    sheet.say("Everything in " + quoted(titleOf(*partition)) + " (" + sizeText(partition->bytes()) +
              " on " + titleOf(*disk) + ") will be deleted." + deleted());
    rows.push_back(ui::labelled("format", ui::label("caption", "Format"),
                                {ui::comboBox("choice", {kDesktopFormat, kFatFormat}, kind_.bind(),
                                              act([this] { frame_.changed(); }))}));
    for (auto &row : volume_.rows(kindOf(kind_.get()), true)) {
      rows.push_back(std::move(row));
    }
    break;
  case Asking::kLabel: {
    title = "Label " + titleOf(*partition);
    verb = "Change";
    if (namesUser(survey, *partition)) {
      rows.push_back(
          ui::labelled("label", ui::label("caption", "User name"), {userNameField(name_)}));
      break;
    }
    auto limit = isFat(*partition->mount) ? kFatLabelSize : kDesktopLabelSize;
    rows.push_back(ui::labelled(
        "label", ui::label("caption", "Label"),
        {ui::field("text", "None", name_.bind(), {.compact = true, .maxLength = limit})}));
    break;
  }
  case Asking::kRename:
    title = "Rename Partition";
    verb = "Rename";
    rows.push_back(ui::labelled(
        "name", ui::label("caption", "Name"),
        {ui::field("text", "None", name_.bind(), {.compact = true, .maxLength = 36})}));
    break;
  case Asking::kGrow:
    title = "Grow " + titleOf(*partition);
    verb = "Grow";
    sheet.say("It can grow to " + sizeText(reach(survey, *partition) * partition->blockSize) + ".");
    sizeRow("As large as possible");
    break;
  case Asking::kDelete:
    title = "Delete Partition";
    verb = "Delete";
    destroys = true;
    sheet.say("Delete " + quoted(titleOf(*partition)) + ", " + sizeText(partition->bytes()) +
              " on " + titleOf(*disk) + ", and everything in it?" + deleted());
    break;
  case Asking::kTable: {
    title = "Erase Disk";
    verb = "Erase";
    destroys = true;
    auto count = partitionsOf(survey, *disk).size();
    auto held = found_->held.find(disk->name);
    sheet.say("Erase " + titleOf(*disk) + ", " + sizeText(disk->bytes()) + ", " +
              (count ? "and delete its " + std::to_string(count) +
                           ((count == 1) ? " partition" : " partitions")
                     : "and give it an empty partition table") +
              "?" + ((held != found_->held.end()) ? " It " + held->second + "." : ""));
    break;
  }
  case Asking::kNothing:
    break;
  }

  auto asksNothing = rows.empty();
  if (!asksNothing) {
    sheet.fields(std::move(rows));
  }
  if (!wrong_.empty()) {
    sheet.say(wrong_, ui::LabelStyle::Heading);
  }
  auto cancel = act([this] { dismiss(); });
  auto answer = act([this] { submit(); });
  sheet.answer({destroys ? ui::button("act", verb, answer, !frame_.busy())
                         : ui::defaultButton("act", verb, answer, !frame_.busy()),
                ui::button("cancel", "Cancel", cancel)});
  auto dialog = sheet.dialog("asking", title, cancel);
  if (asksNothing) {
    dialog.focusOn = "cancel";
  }
  root.popups.push_back(std::move(dialog));
}

// ---- Doing ----

void DisksPage::perform(std::string doing, Worker::Operation operation) {
  dismiss();
  frame_.perform(std::move(doing), std::move(operation));
}

void DisksPage::submit() {
  if (frame_.busy()) {
    return;
  }
  wrong_.clear();
  uint64_t bytes = 0;
  auto sized = (asking_ == Asking::kCreate) || (asking_ == Asking::kGrow);
  if (sized && !size_.get().empty() && !parseSize(size_.get(), bytes)) {
    wrong_ = quoted(size_.get()) + " is not a size such as 512 MB or 100 GB.";
    frame_.changed();
    return;
  }

  auto found = found_;
  auto name = subject_.partition;
  const auto *partition = name.empty() ? nullptr : find(found->survey, name);
  switch (asking_) {
  case Asking::kCreate:
    create();
    return;
  case Asking::kFormat:
    format();
    return;
  case Asking::kLabel:
    if (FirstProblem problem;
        namesUser(found->survey, *partition) && !canName(name_.get(), problem)) {
      wrong_ = sentence(problem.text);
      frame_.changed();
      return;
    }
    perform("Changing the label of " + titleOf(*partition),
            [found, name, label = name_.get()](Services &services, Told &) {
              return [](Services &services, Found found, std::string name,
                        std::string label) -> base::Async<bool> {
                std::string kept;
                co_return co_await relabel(services, *find(found->survey, name), label, kept);
              }(services, found, name, label);
            });
    return;
  case Asking::kRename:
    perform("Renaming " + titleOf(*partition),
            [found, name, to = name_.get()](Services &services, Told &) {
              return renamePartition(services, found->survey, *find(found->survey, name), to);
            });
    return;
  case Asking::kGrow:
    perform("Growing " + titleOf(*partition), [found, name, bytes](Services &services, Told &) {
      return growPartition(services, found->survey, *find(found->survey, name), bytes);
    });
    return;
  case Asking::kDelete:
    perform("Deleting " + titleOf(*partition), [found, name](Services &services, Told &) {
      return deletePartition(services, found->survey, *find(found->survey, name));
    });
    return;
  case Asking::kTable:
    perform("Erasing " + titleOf(*findDisk(found->survey, subject_.disk)),
            [found, disk = subject_.disk](Services &services, Told &) {
              return createTable(services, found->survey, *findDisk(found->survey, disk));
            });
    return;
  case Asking::kNothing:
    return;
  }
}

void DisksPage::create() {
  auto purpose = purpose_.get();
  auto files = (purpose == kFiles) || (purpose == kShared);
  NewVolume volume;
  if (files &&
      !volume_.read((purpose == kShared) ? Kind::kFat : Kind::kDesktop, true, volume, wrong_)) {
    frame_.changed();
    return;
  }

  NewPartition wanted;
  wanted.first = subject_.space;
  if (!size_.get().empty()) {
    (void)parseSize(size_.get(), wanted.bytes);
  } else if (!files) {
    wanted.bytes = (purpose == kSystem) ? kSlotBytes : kEfiBytes;
  }
  if (purpose == kSystem) {
    wanted.type = typeOf(Use::kSystem);
    wanted.name = kSlotName;
  } else if (purpose == kBoot) {
    wanted.type = typeOf(Use::kEfi);
    wanted.name = "EFI System";
    volume.kind = Kind::kFat;
    volume.label = "EFI";
    if (!randomUuid(volume.uuid)) {
      wrong_ = "Could not generate an identifier for it.";
      frame_.changed();
      return;
    }
  } else {
    wanted.type = typeOf((purpose == kShared) ? Use::kFat : Use::kDesktop);
    wanted.name = volume.label;
  }

  // A system slot is left empty, for an install to write.
  auto formatting = purpose != kSystem;
  auto making = std::make_shared<NewVolume>(std::move(volume));
  perform("Making a partition", [found = found_, disk = subject_.disk, wanted, making,
                                 formatting](Services &services, Told &told) {
    return [](Services &services, Told &told, Found found, std::string disk, NewPartition wanted,
              std::shared_ptr<NewVolume> volume, bool formatting) -> base::Async<bool> {
      std::string made;
      const auto *on = findDisk(found->survey, disk);
      if (!co_await createPartition(services, found->survey, *on, wanted, made)) {
        co_return false;
      }
      if (!formatting) {
        co_return true;
      }
      Survey after;
      if (!co_await survey(services, after)) {
        co_return false;
      }
      const auto *partition = find(after, made);
      if (!partition) {
        co_return services.report().fail("the new partition has gone");
      }
      Formatted formatted;
      auto okay = canFormat(after, *partition, *volume, services.report()) &&
                  co_await setup::format(services, *partition, *volume, formatted);
      wipe(volume->password);
      told.recovery = formatted.recovery;
      co_return okay;
    }(services, told, found, disk, wanted, making, formatting);
  });
}

void DisksPage::format() {
  NewVolume volume;
  FirstProblem problem;
  const auto *partition = find(found_->survey, subject_.partition);
  if (!volume_.read(kindOf(kind_.get()), true, volume, wrong_)) {
    frame_.changed();
    return;
  }
  if (!canFormat(found_->survey, *partition, volume, problem)) {
    wrong_ = sentence(problem.text);
    frame_.changed();
    return;
  }
  auto making = std::make_shared<NewVolume>(std::move(volume));
  perform("Formatting " + titleOf(*partition), [found = found_, name = subject_.partition,
                                                making](Services &services, Told &told) {
    return [](Services &services, Told &told, Found found, std::string name,
              std::shared_ptr<NewVolume> volume) -> base::Async<bool> {
      Formatted formatted;
      auto okay = co_await setup::format(services, *find(found->survey, name), *volume, formatted);
      wipe(volume->password);
      told.recovery = formatted.recovery;
      co_return okay;
    }(services, told, found, name, making);
  });
}

void DisksPage::mark() {
  if (!canMark()) {
    return;
  }
  const auto *partition = this->partition();
  auto marking = !partition->mount->userVolume;
  frame_.perform((marking ? "Marking " : "Unmarking ") + titleOf(*partition),
                 [found = found_, name = partition->name, marking](Services &services, Told &) {
                   return markUserVolume(services, *find(found->survey, name)->mount, marking);
                 });
}
} // namespace desktop::setup::app
