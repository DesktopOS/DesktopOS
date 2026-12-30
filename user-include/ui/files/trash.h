#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

// The Trash: where deleting in Files and the file dialogs puts what it deletes, on the volume it
// was on, until it is put back or deleted for good. See library/ui/files.md#the-trash. All but
// trashPlaces() read and write the volume as they are called, so they belong on a thread of their
// own, as Operations' is.
namespace desktop::ui::files {

// A volume with a Trash: where it is mounted, its device as stat() has it, and the folder that is
// its Trash, which is made as something is first put there.
struct TrashPlace {
  std::string volume;
  uint64_t device = 0;
  std::string folder;
};
using TrashPlaces = std::vector<TrashPlace>;

// The Trash of each volume that has one: the desktopfs volumes this program may write.
Export base::Async<TrashPlaces> trashPlaces(base::Executor &executor);

// The Trash deleting `path` puts it in, or none: for what is on a volume without one, a mount
// point, a Trash, what is in one, and a folder holding one.
Export const TrashPlace *trashFor(const TrashPlaces &places, const std::string &path);

// What one request puts in a volume's Trash. What it is to hold is recorded before any of it moves,
// so nothing is ever there without where it was.
class Export Trashing {
public:
  // `paths` are all that put() may be given.
  Trashing(const TrashPlace &place, std::vector<std::string> paths);
  ~Trashing();
  Trashing(const Trashing &) = delete;
  Trashing &operator=(const Trashing &) = delete;

  // Moves one of them to the Trash, and gives where it is there.
  std::error_code put(const std::string &path, std::string &held);

private:
  std::error_code begin();

  TrashPlace place_;
  std::vector<std::string> paths_;
  std::string folder_; // of this request, or empty until something is put in it
};

// Something in a Trash: where it is there, where it was, and when it was deleted, in Unix seconds.
struct Trashed {
  std::string held;
  std::string from;
  uint64_t deleted = 0;
  bool folder = false;
  uint64_t size = 0; // bytes; nothing for a folder
};

// All there is in every Trash, the last deleted first.
Export std::vector<Trashed> trashed(const TrashPlaces &places);

// Clears away what the Trash kept for `held`, which has been moved out of it or deleted. Does
// nothing for a path that is no item's in a Trash.
Export void leftTrash(const std::string &held);
} // namespace desktop::ui::files
