/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a person approved for applications
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include <filesystem/view.h>
#include <map>
#include <settings/value.h>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::loader {
struct Declaration;
struct LinuxTool;
} // namespace desktop::loader

// What a person answered on each application's review sheet, kept apart from the sheet and from the
// file it is saved in, so the rules are tested on the build machine. See services/policy.md.
namespace desktop::policy {

// One thing an application's manifest declares that a person approves or declines: a `uses` entry
// a person is asked about (loader::bundleUse) or a folder its `files` names.
struct Item {
  enum class Kind : uint8_t { kUse, kFolder };
  Kind kind = Kind::kUse;

  // The `uses` entry, or the folder's path.
  std::string name;

  // Whether a folder is written rather than only read.
  bool write = false;

  bool operator==(const Item &) const = default;
};

// The answer about whether a Linux guest may use the computer's game controllers, kept as a use no
// manifest declares: of HID devices, Linux is given only those. See services/policy.md#linux.
inline constexpr const char *kLinuxControllers = "devices:hid:controllers";

// What a Linux tool (services/vms.md#linux-tools) asks a person for: what itemsOf says of its
// declaration, and with the profile `desktop`, to run the host's commands under it, kept as
// loader::kInspectUse, a use no manifest declares either.
std::vector<Item> itemsOf(const loader::Declaration &declaration, const loader::LinuxTool &tool);

// What `declaration` asks a person for: its `uses` entries a person is asked about, then its
// folders, each in the order declared. The rest, `jit` among it, an application has as declared.
std::vector<Item> itemsOf(const loader::Declaration &declaration);

// The answers kept for one application, and what its bundle held when it was last opened.
struct Review {
  std::vector<Item> approved;
  std::vector<Item> declined;

  // The bundle's stamp as of the opening that kept it, which a later opening compares with the
  // bundle's then (services/policy.md#changed-applications); empty when none was kept, as for
  // answers the test suite wrote.
  std::string stamp;

  bool operator==(const Review &) const = default;
};

// What a person approved, by application. An application is named as the Loader names it: an
// installed bundle's program by its path, such as /User/Apps/Doom/Doom.
class Approvals {
public:
  // Replaces what is held with the answers in `value`, as save() writes them, leaving out any item
  // that is malformed or that a person is no longer asked about. False if `value` is not that
  // shape at all.
  bool load(const settings::Value &value);
  settings::Value save() const;

  // The answers kept for `application`, or null if it was never reviewed.
  const Review *find(std::string_view application) const;

  // What of `declared` has no answer for `application`: everything for one never reviewed, and for
  // one reviewed, what its manifest declares since, which includes a folder now written that was
  // only read when it was answered.
  std::vector<Item> unanswered(std::string_view application,
                               const std::vector<Item> &declared) const;

  // What of `declared` is approved for `application`.
  std::vector<Item> approved(std::string_view application, const std::vector<Item> &declared) const;

  // Records answers for `application`, each replacing an earlier answer to the same item.
  void answer(const std::string &application, const std::vector<Item> &approved,
              const std::vector<Item> &declined);

  // Approves the folder `path` for `application`, which a person chose for it in a file dialog, in
  // place of an earlier answer about that folder: to change if `write` says so or it was already
  // approved to change.
  void approveFolder(const std::string &application, const std::string &path, bool write);

  // Declines an item approved for `application`, as the Privacy page revokes it. False if it was
  // not approved.
  bool revoke(std::string_view application, const Item &item);

  // Forgets every answer for `application`, and its stamp, so its next opening asks again. False
  // if there were none.
  bool forget(std::string_view application);

  // The stamp kept for `application`, or empty for none.
  std::string stampOf(std::string_view application) const;

  // Keeps `stamp` for `application`, which keeps an entry for it even with nothing answered.
  void keepStamp(const std::string &application, std::string stamp);

  const std::map<std::string, Review, std::less<>> &all() const { return reviews_; }

private:
  std::map<std::string, Review, std::less<>> reviews_;
};
} // namespace desktop::policy
