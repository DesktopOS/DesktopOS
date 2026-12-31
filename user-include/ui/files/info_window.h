#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <locale/locale.h>
#include <memory>
#include <optional>
#include <string>
#include <ui/commands.h>
#include <ui/controls.h>
#include <ui/files/browser.h>
#include <vector>

namespace desktop::window {
struct Event;
}

// A window saying what is known of the entries selected in a browser, or with none selected of the
// folder it shows: where each is, how much it holds, when it was modified, who may do what with it,
// and a file's checksum when asked. It follows the selection while it is open. It is a modeless
// dialog of the browser's window, as the preview window is (ui/files/preview_window.h). See
// library/ui/files.md#info.
namespace desktop::ui::files {

// What a file or folder says of itself.
struct Facts {
  // Whether anything is at the path, and whether that is a folder. A link is what it leads to,
  // unless that is gone.
  bool there = false;
  bool folder = false;
  uint64_t size = 0;      // bytes
  uint64_t allocated = 0; // bytes it takes on its volume
  uint64_t modified = 0;  // Unix seconds, or zero when unknown
  uint32_t mode = 0;      // permission bits, as POSIX has them
  bool writable = false;  // whether they and its volume both let it be written
  std::string target;     // where a link leads, as it says
};

// How much is in some folders, and in the folders in them, as far as they have been gone over, with
// the files given beside them.
struct Contents {
  uint64_t files = 0; // anything but a folder
  uint64_t folders = 0;
  uint64_t bytes = 0;
  uint64_t allocated = 0;
  uint64_t unread = 0; // folders that could not be read
  bool done = false;
};

// How far a file's SHA-256 has come, and what it is, or that the file could not be read, once done.
struct Digest {
  uint64_t bytes = 0;
  std::string sha256; // in lowercase hexadecimal
  bool done = false;
};

class Export InfoWindow {
public:
  struct Options {
    // Finds out about these paths, answering with described(), where there is one alone, and
    // measured() as often as there is more to say; and calculates a file's SHA-256, answering with
    // digested() likewise. `stop` ends all of that, which has no more use. Examiner does these.
    std::function<void(std::vector<std::string> paths, uint64_t request)> look;
    std::function<void(std::string path, uint64_t request)> digest;
    std::function<void()> stop;

    // Puts text on the clipboard.
    std::function<void(std::string text)> copy;

    // The picture made of what an item holds, or null (Browser::Options::thumbnail).
    std::function<std::shared_ptr<const Thumbnail>(const Item &)> thumbnail;
  };

  static constexpr const char *kPopup = "info";
  static constexpr float kWidth = 440;

  explicit InfoWindow(Options options) : options_(std::move(options)) {}
  InfoWindow(const InfoWindow &) = delete;
  InfoWindow &operator=(const InfoWindow &) = delete;

  // Opens it on what `browser` has selected, and closes it. The owner rebuilds its declaration.
  void show(const Browser &browser);
  void close();
  bool shown() const { return shown_; }

  // The browser's selection or folder changed, or was listed again: says what is known of that
  // instead while it is open, unless it is as it was.
  void follow(const Browser &browser);

  // What it is about.
  const std::vector<Item> &items() const { return items_; }

  // Answers to Options, dropped where another has been asked for since.
  void described(uint64_t request, Facts facts);
  void measured(uint64_t request, Contents contents);
  void digested(uint64_t request, Digest digest);

  // How sizes, times and counts are written: en-US by default. See Browser::conventions.
  void conventions(locale::Locale locale) { locale_ = std::move(locale); }

  // The window, to attach to an element of the owner's declaration while it is shown. `owner`
  // guards its actions.
  Popup popup(const Lifetime &owner);

  // Info, on Super+I, for the owner's commands: opens the window, or closes it.
  Command command(Browser &browser, bool enabled = true);

  // Escape, which closes it, for the owner's intercept, since the browser has the keyboard. True
  // when it took the event.
  bool accept(const window::Event &event);

private:
  void look(std::vector<Item> items);
  Element heading() const;
  std::string size() const;
  std::string permissions() const;
  std::vector<Element> checksum(const Lifetime &owner);

  Options options_;
  locale::Locale locale_;
  bool shown_ = false;
  std::vector<Item> items_;
  // The last request, and which looks and which calculates what is shown.
  uint64_t requests_ = 0, looking_ = 0, calculating_ = 0;
  std::optional<Facts> facts_;
  std::optional<Contents> contents_;
  std::optional<Digest> digest_;
};
} // namespace desktop::ui::files
