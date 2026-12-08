/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Setup's Install page
 *   Desktop Applications
 **********************************************************/
#include "installpage.h"
#include "../../library/setup/bootfiles.h"
#include "../../library/setup/build.h"
#include "../../library/setup/firmware.h"

#include <algorithm>
#include <base/power.h>
#include <memory>
#include <utility>

namespace desktop::setup::app {
namespace {

// Where the build comes from.
constexpr const char *kRunning = "running";
constexpr const char *kFetched = "fetched";

constexpr float kDialogWidth = 420;

// What to do about what is in the way.
const char *advice(Problem problem) {
  switch (problem) {
  case Problem::kNoBootFiles:
    return "A build from the web or a folder can be installed instead.";
  case Problem::kNoTable:
    return "Preparing the disk gives it one, and erases it.";
  case Problem::kNoSlot:
    return "Preparing the disk makes two, so that one build is kept while the next is written.";
  case Problem::kNoEsp:
    return "Preparing the disk makes one.";
  case Problem::kRunningSystem:
    return "Preparing the disk makes a second system partition.";
  case Problem::kSlotTooSmall:
    return "Grow it on the Disks page, or delete it and prepare the disk.";
  case Problem::kHolds:
    return "Rename the partition on the Disks page to keep what it holds, or delete it, and "
           "prepare "
           "the disk.";
  case Problem::kSeveralEsps:
    return "The command “sysinstall --esp” can be told which.";
  case Problem::kNoSpace:
    return "Delete what is not needed there.";
  case Problem::kEspNotMounted:
    return "Format it as FAT32 on the Disks page if nothing in it is needed.";
  case Problem::kUnconfirmed:
    return "Keep This Build ends the count.";
  default:
    return "";
  }
}

// The partitions a plan makes, as a clause.
std::string describe(const Disk &disk, const Preparation &plan) {
  std::vector<std::string> parts;
  for (const auto &space : plan.efi) {
    parts.push_back("an EFI system partition of " + sizeText(space.count * disk.blockSize));
  }
  if (!plan.slots.empty()) {
    auto size = sizeText(plan.slots.front().count * disk.blockSize);
    parts.push_back((plan.slots.size() == 1) ? "a system partition of " + size
                                             : "two system partitions of " + size + " each");
  }
  for (const auto &space : plan.user) {
    parts.push_back("a user volume of " + sizeText(space.count * disk.blockSize));
  }
  return joined(parts);
}

bool anyUserVolume(const Survey &survey) {
  return std::any_of(survey.disks.begin(), survey.disks.end(), [&](const Disk &disk) {
    return (disk.medium != ::Medium::MEMORY) && hasUserVolume(survey, disk);
  });
}

// Whether the running system's volume or /User is on a disk.
bool inUse(const Survey &survey, const Disk &disk) {
  auto partitions = partitionsOf(survey, disk);
  return std::any_of(partitions.begin(), partitions.end(), [&](const Partition *partition) {
    return (survey.system && (survey.system->source == partition->name)) ||
           (survey.user && (survey.user->source == partition->name));
  });
}

// Where an install goes and what it replaces.
std::string planned(const Target &target) {
  auto text = "The system goes into partition " + target.slot->name;
  if (target.slot->mount && !target.slot->mount->seal.empty()) {
    text += ", over the build sealed " + shortSeal(target.slot->mount->seal);
  }
  text += ", and its boot files into " + target.esp->mount->target + ".";
  if (target.lastCopy) {
    text += " There is one system partition, so the disk starts nothing until the install has "
            "finished.";
  } else if (!target.installed.seal.empty() && !target.installed.counting) {
    text += " The build installed now, sealed " + shortSeal(target.installed.seal) +
            ", is kept to fall back to.";
  }
  return text;
}

base::Async<bool> installing(Services &services, Told &told, Found found, std::string name,
                             std::string source, bool removable) {
  auto &report = services.report();
  const auto &survey = found->survey;
  std::unique_ptr<Build> build;
  if (source.empty()) {
    build = std::make_unique<RunningBuild>(services, survey);
  } else {
    build = std::make_unique<FetchedBuild>(source, report);
  }

  // A fetched build's manifest says enough to find that it is installed already, before the rest is
  // fetched.
  Target target;
  if (!co_await build->identify() || (source.empty() && !co_await build->load()) ||
      !chooseTarget(survey, {.disk = name}, build->systemBytes(), target, report)) {
    co_return false;
  }
  auto title = "DesktopOS" + (build->version().empty() ? "" : " " + build->version()) +
               ", sealed " + shortSeal(build->seal()) + ",";
  if (alreadyInstalled(survey, target, *build)) {
    told.note = title + " is installed there already, so nothing was written.";
    co_return source.empty() || (source == target.installed.source) ||
        recordSource(target.esp->mount->target, source, report);
  }
  if (!source.empty() && !co_await build->load()) {
    co_return false;
  }

  auto commandLine = defaultCommandLine(target, *build);
  if (!checkTarget(survey, target, *build, false, report) ||
      !checkCommandLine(commandLine, report) ||
      !co_await setup::install(services, target, *build, commandLine, removable)) {
    co_return false;
  }
  told.installed = title + " is installed.";

  // The firmware finds a removable disk's build by itself. Without an entry the build is installed
  // all the same.
  auto added = false;
  if (!removable && !co_await addBootEntry(services, *target.esp, added)) {
    told.installed += " The firmware could not be told to start it, so it has to be chosen in the "
                      "firmware's own menu: " +
                      installedLoader() + ".";
  }
  co_return true;
}

base::Async<bool> preparing(Services &services, Told &told, Found found, std::string name,
                            bool erase, bool user, std::shared_ptr<NewVolume> volume) {
  auto &report = services.report();
  const auto *survey = &found->survey;
  const auto *disk = findDisk(*survey, name);
  Survey after;
  if (erase) {
    if (!co_await createTable(services, *survey, *disk) ||
        !co_await setup::survey(services, after)) {
      co_return false;
    }
    survey = &after;
    disk = findDisk(after, name);
    if (!disk) {
      co_return report.fail("%s has gone", name.c_str());
    }
  }
  Preparation wanted;
  Formatted formatted;
  auto okay = plan(*survey, *disk, false, user, wanted, report) &&
              co_await setup::prepare(services, *survey, *disk, wanted, *volume, formatted);
  wipe(volume->password);
  told.recovery = formatted.recovery;
  co_return okay;
}

base::Async<bool> confirming(Services &services, Told &, Found found) {
  std::string directory;
  co_return confirmBoot(found->survey, directory, services.report()) != Confirmed::kFailed;
}

// Everything is written and flushed, so Power can end this program without waiting for it.
base::Async<bool> restarting(Services &services, Told &) {
  long error = 0;
  power::restart("Setup installed a build", error, true);
  co_return services.report().fail("the machine did not restart (%ld)", error);
}
} // namespace

// ---- What is chosen ----

void InstallPage::surveyed(Found found) {
  auto was = disk() ? disk()->name : std::string();
  found_ = std::move(found);
  titles_.clear();
  names_.clear();
  std::string best;
  std::pair<int, uint64_t> ranked;
  for (const auto &disk : found_->survey.disks) {
    if (disk.readOnly || (disk.medium == ::Medium::MEMORY)) {
      continue;
    }
    titles_.push_back(titleOf(disk) + ", " + sizeText(disk.bytes()) + " (" + disk.name + ")");
    names_.push_back(disk.name);

    // At first a disk that is ready for an install, or else one this system does not run from, or
    // else one inside the machine, and the largest of several.
    const auto &prospect = found_->prospects.at(disk.name);
    std::pair<int, uint64_t> rank{
        ((disk.name == was) ? 8 : 0) + (prospect.obstacles.empty() ? 4 : 0) +
            (!inUse(found_->survey, disk) ? 2 : 0) + ((disk.medium != ::Medium::USB) ? 1 : 0),
        disk.bytes()};
    if (best.empty() || (rank > ranked)) {
      ranked = rank;
      best = titles_.back();
    }
  }
  chosen_.set(best);
  if (from_.get().empty()) {
    from_.set(found_->running.installable ? kRunning : kFetched);
  }
  suggestSource();
}

void InstallPage::suggestSource() {
  const auto *now = prospect();
  if (source_.get().empty() && now && now->obstacles.empty()) {
    source_.set(now->target.installed.source);
  }
}

const Disk *InstallPage::disk() const {
  auto at = std::find(titles_.begin(), titles_.end(), chosen_.get());
  return (found_ && (at != titles_.end()))
             ? findDisk(found_->survey, names_[static_cast<size_t>(at - titles_.begin())])
             : nullptr;
}

const Prospect *InstallPage::prospect() const {
  const auto *on = disk();
  return on ? &found_->prospects.at(on->name) : nullptr;
}

bool InstallPage::fetching() const { return from_.get() == kFetched; }

std::vector<Obstacle> InstallPage::inTheWay() const {
  std::vector<Obstacle> found;
  if (!found_) {
    return found;
  }
  if (!fetching() && !found_->running.installable) {
    found.push_back(found_->running.problem);
  }
  if (titles_.empty()) {
    found.push_back({Problem::kFailed, "there is no disk to install it on"});
  } else if (const auto *now = prospect()) {
    found.insert(found.end(), now->obstacles.begin(), now->obstacles.end());
  }
  return found;
}

bool InstallPage::canInstall() const {
  return !frame_.busy() && disk() && inTheWay().empty() && (!fetching() || !source_.get().empty());
}

bool InstallPage::canPrepare() const { return !frame_.busy() && disk() && disk()->endUsable; }

bool InstallPage::canConfirm() const {
  const auto *now = prospect();
  return !frame_.busy() && now &&
         std::any_of(now->obstacles.begin(), now->obstacles.end(), [](const Obstacle &obstacle) {
           return obstacle.kind == Problem::kUnconfirmed;
         });
}

// ---- The page ----

ui::Action InstallPage::act(std::function<void()> run) {
  return {frame_.lifetime(), std::move(run)};
}

ui::Element InstallPage::view() {
  std::vector<ui::Element> rows;
  auto version = found_ ? found_->running.version : std::string();
  rows.push_back(ui::labelled(
      "running", ui::label("caption", "Install"),
      {ui::radioButton("choice", "This system" + (version.empty() ? "" : ", DesktopOS " + version),
                       kRunning, from_.bind())}));
  rows.push_back(ui::labelled(
      "fetched", ui::label("caption", ""),
      {ui::radioButton("choice", "A build from the web or a folder", kFetched, from_.bind())}));
  if (fetching()) {
    auto field = ui::field("text", "https://example.com/desktop", source_.bind(),
                           {.compact = true, .maxLength = 1024});
    field.tooltip = "The web address or folder that holds the build’s Install.txt. The "
                    "installed system remembers it, to update from.";
    rows.push_back(ui::labelled("source", ui::label("caption", ""), {std::move(field)}));
  }
  rows.push_back(ui::labelled(
      "disk", ui::label("caption", "On"),
      {ui::comboBox("choice", titles_, chosen_.bind(), act([this] { suggestSource(); }))}));
  auto removable = ui::checkbox("choice", "For any PC the disk is plugged into", removable_.bind());
  removable.tooltip = "Also puts the boot files where firmware looks on a disk it has not started "
                      "before, in place of any other system’s there.";
  rows.push_back(ui::labelled("removable", ui::label("caption", ""), {std::move(removable)}));

  std::vector<ui::Element> parts;
  parts.push_back(ui::grid("choices", std::move(rows)));
  auto obstacles = inTheWay();
  if (!obstacles.empty()) {
    parts.push_back(
        ui::label("needed", "It cannot be installed there yet:", ui::LabelStyle::Heading));
    for (size_t index = 0; index < obstacles.size(); ++index) {
      const auto &obstacle = obstacles[index];
      std::string what = advice(obstacle.kind);
      parts.push_back(ui::paragraph("obstacle-" + std::to_string(index),
                                    sentence(obstacle.text) + (what.empty() ? "" : " " + what)));
    }
  } else if (const auto *now = prospect()) {
    parts.push_back(ui::paragraph("planned", planned(now->target)));
    if (!anyUserVolume(found_->survey)) {
      parts.push_back(ui::paragraph(
          "user", "No disk has a user volume, so the installed system would keep no files. "
                  "Preparing the disk makes one."));
    }
  }
  auto room = ui::spacer("room");
  room.height = ui::fill();
  parts.push_back(std::move(room));

  auto prepares =
      ui::button("prepare", "Prepare Disk…", act([this] { askPrepare(); }), canPrepare());
  prepares.tooltip = "Makes the partitions an install needs that the disk does not have.";
  std::vector<ui::Element> buttons;
  buttons.push_back(std::move(prepares));
  if (canConfirm()) {
    auto keeps = ui::button("confirm", "Keep This Build", act([this] { confirm(); }));
    keeps.tooltip = "Says the running build works, so the next start does not fall back to the one "
                    "before it.";
    buttons.push_back(std::move(keeps));
  }
  buttons.push_back(ui::spacer("gap"));
  buttons.push_back(
      ui::defaultButton("install", "Install", act([this] { install(); }), canInstall()));
  parts.push_back(ui::row("actions", std::move(buttons)));
  auto page = ui::column("page", std::move(parts), {.gap = 8});
  page.height = ui::fill();
  return page;
}

void InstallPage::addCommands(std::vector<ui::Command> &commands) {
  commands.push_back({.id = "install",
                      .title = "Install",
                      .separated = true,
                      .keywords = {"update", "copy", "system"},
                      .enabled = canInstall(),
                      .run = [this] { install(); }});
  commands.push_back({.id = "prepare-disk",
                      .title = "Prepare Disk…",
                      .keywords = {"partition", "slot", "erase"},
                      .enabled = canPrepare(),
                      .run = [this] { askPrepare(); }});
}

// ---- Asking ----

void InstallPage::askPrepare() {
  if (!canPrepare()) {
    return;
  }
  asking_ = Asking::kPrepare;
  subject_ = disk()->name;
  wrong_.clear();
  erase_.set(false);
  user_.set(!hasUserVolume(found_->survey, *disk()));
  volume_.clear();
  volume_.label.set("Data");
  frame_.changed();
}

void InstallPage::dismiss() {
  asking_ = Asking::kNothing;
  volume_.clear();
  frame_.changed();
}

void InstallPage::dialogs(ui::Element &root) {
  auto cancel = act([this] { dismiss(); });
  if (asking_ == Asking::kRestart) {
    Sheet sheet(frame_.fonts(), kDialogWidth);
    sheet.say(installed_ + " Restart to start it.");
    sheet.answer({ui::defaultButton("act", "Restart", act([this] { restart(); })),
                  ui::button("cancel", "Later", cancel)});
    root.popups.push_back(sheet.dialog("installing", "Installed", cancel));
    return;
  }
  if (asking_ != Asking::kPrepare) {
    return;
  }
  const auto &survey = found_->survey;
  const auto *disk = findDisk(survey, subject_);
  if (!disk) {
    asking_ = Asking::kNothing;
    return;
  }

  auto partitions = partitionsOf(survey, *disk);
  auto mustErase = disk->scheme != ::Scheme::GPT;
  FirstProblem needed;
  auto mayErase = std::all_of(partitions.begin(), partitions.end(), [&](const Partition *each) {
    return canDelete(survey, *each, needed);
  });
  auto erase = mustErase || (mayErase && erase_.get());
  Preparation wanted;
  FirstProblem problem;
  auto okay = plan(survey, *disk, erase, user_.get(), wanted, problem);
  if (mustErase && !mayErase) {
    okay = false;
    problem.text = needed.text;
  }

  // A disk without a table that holds nothing loses nothing.
  auto held = found_->held.find(disk->name);
  auto loses = erase && ((disk->scheme != ::Scheme::NONE) || (held != found_->held.end()));

  Sheet sheet(frame_.fonts(), kDialogWidth);
  if (loses) {
    auto count = partitions.size();
    sheet.say("Everything on " + titleOf(*disk) + ", " + sizeText(disk->bytes()) + ", is deleted." +
              (count ? " It has " + std::to_string(count) +
                           ((count == 1) ? " partition." : " partitions.")
                     : "") +
              ((held != found_->held.end()) ? " It " + held->second + "." : ""));
  }
  sheet.say(!okay            ? sentence(problem.text)
            : wanted.empty() ? "It has everything an install needs."
                             : "This makes " + describe(*disk, wanted) + ".");

  if (!mustErase && mayErase && !partitions.empty()) {
    // A user volume it has goes as well, so another is made unless the person says otherwise.
    auto kept = hasUserVolume(survey, *disk);
    sheet.option(ui::checkbox("erase", "Erase the disk first", erase_.bind(),
                              act([this, kept] { user_.set(erase_.get() || !kept); })));
  }
  auto user = ui::checkbox("user-volume", "Make a user volume", user_.bind());
  user.tooltip = "Where your files are kept, in the rest of the free space.";
  sheet.option(std::move(user));
  if (user_.get()) {
    sheet.fields(volume_.rows(Kind::kDesktop, false));
  }
  if (!wrong_.empty()) {
    sheet.say(wrong_, ui::LabelStyle::Heading);
  }
  auto able = okay && (erase || !wanted.empty()) && !frame_.busy();
  auto answer = act([this] { prepare(); });
  sheet.answer({loses ? ui::button("act", "Erase and Prepare", answer, able)
                      : ui::defaultButton("act", "Prepare", answer, able),
                ui::button("cancel", "Cancel", cancel)});
  root.popups.push_back(sheet.dialog("preparing", "Prepare " + titleOf(*disk), cancel));
}

// ---- Doing ----

void InstallPage::install() {
  if (!canInstall()) {
    return;
  }
  frame_.perform(
      "Installing on " + titleOf(*disk()),
      [found = found_, name = disk()->name, source = fetching() ? source_.get() : std::string(),
       removable = removable_.get()](Services &services, Told &told) {
        return installing(services, told, found, name, source, removable);
      },
      [this](const Outcome &outcome) {
        if (outcome.okay && !outcome.told.installed.empty()) {
          installed_ = outcome.told.installed;
          asking_ = Asking::kRestart;
        }
      });
}

void InstallPage::prepare() {
  const auto *on = findDisk(found_->survey, subject_);
  if (!on || frame_.busy()) {
    return;
  }
  wrong_.clear();
  auto volume = std::make_shared<NewVolume>();
  if (user_.get() && !volume_.read(Kind::kDesktop, *volume, wrong_)) {
    frame_.changed();
    return;
  }
  volume->user = true;
  auto erase = (on->scheme != ::Scheme::GPT) || erase_.get();
  auto user = user_.get();
  auto title = titleOf(*on);
  dismiss();
  frame_.perform("Preparing " + title, [found = found_, name = subject_, erase, user,
                                        volume](Services &services, Told &told) {
    return preparing(services, told, found, name, erase, user, volume);
  });
}

void InstallPage::confirm() {
  if (canConfirm()) {
    frame_.perform("Keeping the running build", [found = found_](Services &services, Told &told) {
      return confirming(services, told, found);
    });
  }
}

void InstallPage::restart() {
  dismiss();
  frame_.perform("Restarting",
                 [](Services &services, Told &told) { return restarting(services, told); });
}
} // namespace desktop::setup::app
