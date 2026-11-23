#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

// The files a Viewer window shows, one at a time, and the order it shows them in: as they were
// given, or shuffled, and repeating or not. It runs on the build machine; finding the files is the
// application's (main.cpp). See apps/viewer/README.md#playlists.
namespace desktop::viewer {

struct Entry {
  std::string path;
  std::string name;
  // Its media type, as its name gives it, or empty when that names none.
  std::string type;
  uint64_t size = 0;
  uint64_t modified = 0;
};

// The types the Viewer shows, as its manifest (viewer.json) declares them: pictures, the fonts and
// PDFs Previewer draws, the recordings and films in the containers the media engine reads, and
// those it identifies for media extensions to read, which play where one is installed
// (library/media/extensions.md).
inline constexpr const char *kShown[] = {
    "image/*",         "font/ttf",   "font/otf",         "font/collection",  "application/pdf",
    "audio/wav",       "audio/aiff", "audio/flac",       "audio/mpeg",       "audio/ogg",
    "audio/aac",       "audio/mp4",  "audio/webm",       "audio/x-matroska", "video/mp4",
    "video/quicktime", "video/webm", "video/x-matroska", "video/3gpp",       "video/3gpp2",
    "audio/x-ms-wma",  "audio/ac3",  "audio/eac3",       "audio/vnd.dts",    "audio/x-ape",
    "audio/x-wavpack", "audio/amr",  "video/x-msvideo",  "video/x-ms-asf",   "video/x-flv",
    "video/mp2t",      "video/mpeg", "video/ogg",
};

// Whether a file of `type` is one a folder's playlist shows: of one of kShown's types or a type
// that conforms to one, which `conforms` says of two types. A file given on its own is shown
// whatever it is.
template <typename Conforms> bool shows(std::string_view type, Conforms conforms) {
  for (auto shown : kShown) {
    if (conforms(type, shown)) {
      return true;
    }
  }
  return false;
}

class Playlist {
public:
  explicit Playlist(uint64_t seed = 0) : random_(seed) {}

  // Adds `entries` after those it has, in the order given; in a shuffled order, each at a random
  // place among those not yet shown. The first entry of an empty playlist is shown.
  void add(std::vector<Entry> entries);

  // Forgets every entry.
  void clear();

  bool empty() const { return entries_.empty(); }
  size_t size() const { return entries_.size(); }

  // The entry shown, if any, and its place in the order, counting from zero.
  const Entry *current() const;
  size_t position() const { return at_; }
  // Where the entry shown is in entries(), if any.
  std::optional<size_t> index() const {
    return order_.empty() ? std::nullopt : std::optional<size_t>(order_[at_]);
  }

  // The entry after the one shown in the order, or before it, wrapping around while it repeats;
  // nothing at the end, or the start, while it does not. Index into entries().
  std::optional<size_t> following() const;
  std::optional<size_t> preceding() const;

  // Moves to the entry after the one shown, or before it, as following() and preceding() say;
  // false when there is none there. Moving past the end of a shuffled playlist that repeats
  // shuffles it again, keeping the entry it moves to from being the one just shown where it can.
  bool next();
  bool previous();
  void first();
  void last();

  // Shows the entry at `index` of entries().
  void select(size_t index);

  // Shuffles the order, keeping the entry shown first, or puts it back as the entries were given.
  void shuffle(bool shuffled);
  bool shuffled() const { return shuffled_; }

  // Goes on from the last entry to the first, and back from the first to the last.
  void repeat(bool repeating) { repeating_ = repeating; }
  bool repeating() const { return repeating_; }

  const std::vector<Entry> &entries() const { return entries_; }

private:
  // Shuffles order_ after `from`.
  void scramble(size_t from);

  std::vector<Entry> entries_;
  // Indices of entries_ in the order they are shown, and the place in it of the one shown.
  std::vector<size_t> order_;
  size_t at_ = 0;
  bool shuffled_ = false, repeating_ = false;
  std::mt19937_64 random_;
};
} // namespace desktop::viewer
