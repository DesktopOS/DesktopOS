#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <locale/locale.h>
#include <optional>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <vector>

// Renaming several files at once: what each would be called, and the dialog that shows it and asks.
// Reads and renames nothing itself, so it runs on the build machine's tests. See
// library/ui/files.md#renaming-several.
namespace desktop::ui::files {

// What makes the new names from the old. A folder's name has no extension, and a file's is left as
// it is unless `extensions` says otherwise.
struct NameRule {
  enum class Kind : uint8_t {
    Replace,  // `with` in place of each `find`, ignoring case unless `matchCase`.
    Number,   // A number after the name, or before it, counting from `start`.
    Date,     // The date it was modified, such as 2026-12-31, after the name or before it.
    Capitals, // Other capitals.
  };
  Kind kind = Kind::Replace;
  std::string find, with;
  bool matchCase = false;
  // What is numbered: each file's own name when empty. `start` is digits, and each number has as
  // many of them or more, so 001 goes on to 002.
  std::string name, start = "1";
  bool before = false;
  locale::Capitals capitals = locale::Capitals::kNone;
  bool extensions = false; // For Replace and Capitals.
  bool operator==(const NameRule &) const = default;
};

// An entry to rename, and what it would be called, or keeps its name for: a word or two, such as
// "Already exists".
struct Renamed {
  std::string path;
  bool folder = false;
  uint64_t modified = 0; // Unix seconds, or zero when it is not known
  std::string name{};    // the new one
  std::string problem{};

  // Whether it would have another name than it has.
  Export bool changes() const;
};

// Whether anything in a folder has a name, ignoring case as volumes do.
using NameTaken = std::function<bool(const std::string &folder, std::string_view name)>;

// The longest a name may be, in bytes, as POSIX's NAME_MAX.
inline constexpr size_t kMaximumName = 255;

// Whether a rule can be followed: false for a number to start at that is not one.
Export bool follows(const NameRule &rule);

// Fills in what each entry would be called, in order. One cannot take a name another of them takes
// or keeps, or one something else in its folder has, but may take one another of them leaves.
Export void rename(std::vector<Renamed> &entries, const NameRule &rule,
                   const locale::Locale &locale, const NameTaken &taken);

// The dialog: what to do to the names, over a table of the old names and the new, which follows it
// as it is typed. Belongs to the UI thread.
class Export Renaming {
public:
  Renaming(std::vector<Renamed> entries, locale::Locale locale, NameTaken taken);
  Renaming(const Renaming &) = delete;
  Renaming &operator=(const Renaming &) = delete;

  // `owner` guards its actions, and `accepted` runs when a person presses Rename.
  Popup question(const Lifetime &owner, Action accepted, Action canceled);

  // The entries whose names change, once every new name can be used, or none.
  std::vector<Renamed> changes();

private:
  NameRule rule() const;
  // Works the names out again, if what is asked for changed or `again`.
  void follow(bool again = false);

  std::vector<Renamed> entries_;
  locale::Locale locale_;
  NameTaken taken_;
  std::optional<NameRule> followed_;
  size_t changed_ = 0, refused_ = 0;

  State<std::string> action_, find_, with_, name_, start_, place_, capitals_;
  State<bool> matchCase_, extensions_;
  State<std::optional<size_t>> row_;
};
} // namespace desktop::ui::files
