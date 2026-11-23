#include "playlist.h"
#include <cstdio>
#include <set>
#include <string>
#include <vector>

// The order a Viewer window shows its files in: as given, shuffled, and repeating or not, with
// entries added as each folder is listed. See apps/viewer/README.md#playlists.
namespace desktop::viewer {
namespace {

int failures = 0;

void check(bool condition, const char *message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

std::vector<Entry> named(std::initializer_list<const char *> names) {
  std::vector<Entry> entries;
  for (const auto *name : names) {
    entries.push_back({.path = std::string("/Pictures/") + name, .name = name});
  }
  return entries;
}

std::string shown(const Playlist &playlist) {
  return playlist.current() ? playlist.current()->name : std::string("(none)");
}

void inOrder() {
  Playlist playlist;
  check(playlist.empty() && !playlist.current() && !playlist.next() && !playlist.following(),
        "an empty playlist shows nothing");
  playlist.add(named({"a", "b"}));
  check(shown(playlist) == "a" && playlist.position() == 0, "the first entry added is shown");
  playlist.add(named({"c"}));
  check(shown(playlist) == "a" && playlist.size() == 3, "and stays as more are added");
  check(playlist.following() == 1u && !playlist.preceding(), "the next is the second");
  check(playlist.next() && playlist.next() && shown(playlist) == "c" && !playlist.next() &&
            shown(playlist) == "c" && !playlist.following(),
        "it goes through them in order, and stops at the last");
  check(playlist.previous() && shown(playlist) == "b", "and back");
  playlist.repeat(true);
  playlist.last();
  check(playlist.following() == 0u && playlist.next() && shown(playlist) == "a" &&
            playlist.preceding() == 2u && playlist.previous() && shown(playlist) == "c",
        "repeating, it goes on from the last to the first, and back");
  playlist.select(1);
  check(shown(playlist) == "b" && playlist.position() == 1 && playlist.index() == 1u,
        "an entry is shown by its index");
  playlist.shuffle(true);
  playlist.select(2);
  check(shown(playlist) == "c" && playlist.index() == 2u,
        "and shuffled, by its index in the order given, wherever it is in the order shown");
  playlist.shuffle(false);
  check(!Playlist().index(), "an empty playlist has no index shown");

  Playlist one;
  one.repeat(true);
  one.add(named({"only"}));
  check(!one.following() && !one.next() && !one.preceding(),
        "a single entry has nothing after it, repeating or not");
}

void shuffled() {
  Playlist playlist(7);
  std::vector<Entry> many;
  for (int index = 0; index < 20; ++index) {
    many.push_back({.path = "/" + std::to_string(index), .name = std::to_string(index)});
  }
  playlist.add(many);
  playlist.next();
  playlist.next();
  auto before = shown(playlist);
  playlist.shuffle(true);
  check(playlist.shuffled() && shown(playlist) == before && playlist.position() == 0,
        "shuffling keeps the entry shown, first");
  std::set<std::string> seen{shown(playlist)};
  std::vector<std::string> order{shown(playlist)};
  while (playlist.next()) {
    seen.insert(shown(playlist));
    order.push_back(shown(playlist));
  }
  check(seen.size() == 20, "and shows every entry once");
  std::vector<std::string> given;
  for (const auto &entry : many) {
    given.push_back(entry.name);
  }
  check(order != given, "in another order");

  playlist.add(named({"late"}));
  check(playlist.following() && playlist.entries()[*playlist.following()].name == "late",
        "an entry added to a shuffled playlist at its end comes after the entry shown");

  playlist.repeat(true);
  check(playlist.next() && shown(playlist) == "late", "it shows the entry added");
  check(!playlist.following(), "a shuffled playlist does not know what follows its end yet");
  check(playlist.next() && shown(playlist) != "late" && playlist.position() == 0,
        "and repeating, shuffles again past the end, not starting with the entry just shown");

  auto showing = shown(playlist);
  playlist.shuffle(false);
  check(!playlist.shuffled() && shown(playlist) == showing &&
            playlist.entries()[playlist.position()].name == showing,
        "unshuffled, it keeps the entry shown, in the order given");
}

void types() {
  auto conforms = [](std::string_view type, std::string_view family) {
    return family.ends_with("/*") ? type.starts_with(family.substr(0, family.size() - 1))
                                  : type == family;
  };
  check(shows("image/png", conforms) && shows("video/mp4", conforms) &&
            shows("audio/flac", conforms) && shows("font/ttf", conforms) &&
            shows("application/pdf", conforms),
        "a folder's pictures, films, recordings, fonts and PDFs are shown");
  check(shows("video/x-msvideo", conforms) && shows("audio/ac3", conforms),
        "and films and recordings in containers a media extension may read");
  check(!shows("text/plain", conforms) && !shows("application/zip", conforms) &&
            !shows("font/woff2", conforms) && !shows("", conforms),
        "and not its text, archives, what the system does not draw, or what is not known");
}
} // namespace
} // namespace desktop::viewer

int main() {
  desktop::viewer::inOrder();
  desktop::viewer::shuffled();
  desktop::viewer::types();
  std::fprintf(stderr, "Viewer playlist: %d failures\n", desktop::viewer::failures);
  return desktop::viewer::failures ? 1 : 0;
}
