#pragma once

#include "schema.h"
#include <cstdint>
#include <desktop/export.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What a window would lose if its program ended: the work a person has not saved, and where in it
// they were. Each window keeps a draft of its own under a name of its own, in the program's state
// directory, and the window that takes its place reads it. ui::Draft writes one as a person works.
// See library/settings.md, Drafts.
namespace desktop::settings::drafts {

struct Draft {
  // What the program needs to know to open it again: a JSON object of the program's own, such as
  // the file it is of and where the caret was.
  Value about;

  // The work itself, whatever its bytes are. Empty for a window with nothing unsaved.
  std::string text;

  bool operator==(const Draft &) const = default;
};

// A draft found in a program's directory, without its text.
struct Listed {
  std::string id;
  Value about;

  // How long its text is, and when it was last written, in seconds since the epoch.
  uint64_t size = 0;
  int64_t written = 0;

  // A window has it: Hold::take would be refused.
  bool held = false;
};

// Where a program's drafts are: /User/State/<program>/Drafts.
Export std::string directory(std::string_view program);

// A name no other draft has, and whether a name may be one: letters, digits and hyphens, at most
// 64 of them.
Export std::string newId();
Export bool usable(std::string_view id);

// A draft kept for one window while it is open, so that no other takes it, whichever process that
// is in. The hold goes with the process, however it ends, and the draft stays.
class Export Hold {
public:
  Hold() = default;
  ~Hold();
  Hold(Hold &&other) noexcept;
  Hold &operator=(Hold &&other) noexcept;
  Hold(const Hold &) = delete;
  Hold &operator=(const Hold &) = delete;

  // Holds the draft `id` in `directory`, whether or not there is one yet. Not valid if another
  // window has it or the directory cannot be made.
  static Hold take(const std::string &directory, std::string_view id);

  bool valid() const { return file_ >= 0; }
  const std::string &id() const { return id_; }

  // The draft; nothing where there is none, or with `error` set where it cannot be read.
  std::optional<Draft> read(Diagnostic &error) const;

  // Replaces the draft in one request, so that a stop part way leaves the last one whole.
  bool write(const Draft &draft, Diagnostic &error) const;

  // Removes the draft. The name stays held.
  void remove() const;

private:
  std::string path() const;

  std::string directory_, id_;
  int file_ = -1;
};

// The drafts in `directory`, the one written last first. Anything there that is not a draft is
// passed over.
Export std::vector<Listed> list(const std::string &directory);
} // namespace desktop::settings::drafts
