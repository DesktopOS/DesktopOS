#pragma once
#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <cstdint>
#include <desktop/export.h>
#include <display/color.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <ui/files/preview_window.h>

// Decoding pictures, and reading text, for a preview in a helper rather than in the program showing
// it, which may see every file a person has: the Files application and the Open service, whose file
// dialogs show previews too. See library/ui/files.md#previews.
namespace desktop::ui {
class WindowHost;
}

namespace desktop::ui::files {

// Where the helper is installed, and the startup handle it is given its request on, one message
// written before it starts, and answers on.
inline constexpr const char *kPreviewerProgram = "/Desktop/Tools/Previewer";
inline constexpr uint32_t kPreviewStartupHandle = 1;

// The system's fonts, which the helper may read as well as the file, for a document naming fonts it
// does not embed.
inline constexpr const char *kSystemFonts = "/Desktop/Fonts";

// The most entries of an archive a preview lists: the first of one holding more.
inline constexpr uint32_t kLargestListing = 5000;

// The most text a preview shows: the start of a file holding more.
inline constexpr size_t kLargestPreviewText = 1u << 20;

// The most memory the helper may own, in bytes: room for the largest file it reads whole (128 MB)
// and the largest picture it decodes (64 Mi pixels at four bytes each), with what decoding them
// takes besides. A file made to need more ends its helper instead of taking memory from everything
// else.
inline constexpr uint64_t kPreviewerMemory = 1ull << 30;

// Shows files, one at a time, each in Previewer started restricted to reading that one file and the
// system's fonts, with no other service but audio, and the GPU for a file named as a film, so that
// what a file does to the decoder reaches nothing else. The helper stays while the file is shown,
// to give an animation's frames, and ends when the next file is shown or stop() is called. A helper
// that has not answered within kTimeout of being asked is ended. Belongs to the executor's thread;
// stop it before the executor drains.
class Export Previewer {
public:
  static constexpr uint64_t kTimeout = 10000000; // microseconds

  explicit Previewer(base::Executor &executor);
  ~Previewer();
  Previewer(const Previewer &) = delete;
  Previewer &operator=(const Previewer &) = delete;

  // Decodes the picture at `path`, an absolute path, to no more than `width` by `height` pixels,
  // keeping its proportions, or reads the text it holds, drawing what has no size in pixels of its
  // own at `scale` pixels to a logical unit, or with `fill` as large as fits, and a document's page
  // `page` first. A picture's pixels are in the space `primaries` make with sRGB's curve, which its
  // image says, as the window showing it draws in (window::Configuration::colorPrimaries). Ends the
  // file shown before, if there is one, whose decode, if it is under way, answers Stopped.
  base::Async<Preview> decode(std::string path, uint32_t width, uint32_t height, float scale = 1,
                              bool fill = false, uint32_t page = 0,
                              display::color::Primaries primaries = display::color::kSrgb);

  // The next frame of the animation the last decode answered, once it is due to be shown, the
  // first frame having been due when that decode answered; or null once the animation has ended,
  // another file is shown, or the helper failed.
  base::Async<sk_sp<SkImage>> nextFrame();

  // Has the helper show the pictures of the film the last decode answered on a surface embedded in
  // the window showing it, through the surface's channel (ui/image.h, Embedded), which is the only
  // place they are shown; false where it cannot. A later surface, as the film's picture moves to
  // another window, replaces the one before. See Preview.present.
  base::Async<bool> present(base::Channel surface);

  // Page `index` of the document the last decode answered, counting from zero, drawn as the first
  // was; or null when it could not be drawn, another file is shown, or the helper failed.
  base::Async<sk_sp<SkImage>> page(uint32_t index);

  // Plays the recording or film the last decode answered, from where it is; false when it cannot,
  // which a film never answers, since it plays silently without an audio output. Pauses it, and
  // goes to `milliseconds` into it.
  base::Async<bool> play();
  base::Async<bool> pause();
  base::Async<bool> seek(uint64_t milliseconds);

  // How loud the recording or film plays from now on: `percent` of the way up the volume's decibel
  // scale (audio/volume.h), 0 silent and 100 as recorded. See Preview.volume.
  base::Async<bool> volume(float percent);

  // Where playing the recording or film has got to, once that has changed since `since`, the
  // generation an earlier answer gave, or at once for 0; or nothing once another file is shown or
  // the helper failed. Waits as long as nothing changes, so no deadline applies.
  struct Played {
    uint64_t generation = 0;
    Playback playback;
  };
  base::Async<std::optional<Played>> playback(uint64_t since);

  // Ends the file shown: its helper, and any decode or frame under way, which answers promptly.
  void stop();

  base::Executor &executor() { return executor_; }

private:
  struct Running;
  base::Executor &executor_;
  std::shared_ptr<Running> running_;
  uint64_t generation_ = 0;
};

// Whether a file of this name is of a type a thumbnail is made of: a picture, a PDF, or a document
// or book that carries a picture of itself (library/ui/files.md#thumbnails).
Export bool pictured(std::string_view name);

// How long a decode asked to settle waits, for a person resizing the window to stop.
inline constexpr uint64_t kSettle = 250000; // microseconds

// Decodes `path` with `previewer` as a host's asynchronous work, as `decoding` says, at the scale
// of the host's window and as many pixels as its screen has for 0, and gives what it answers to the
// pane's decoded() unless `owner` has been canceled, drawing it when it arrives; then gives an
// animation's frames to the pane's frame() as each is due, or plays a recording or film and gives
// where it has got to to the pane's played(), and a film's pictures to its frame(), until the
// previewer moves on. A recording or film plays as loud as the pane says (PreviewPane::audible).
// One asked to settle waits kSettle first, and decodes only if the pane still wants it. For
// PreviewPane::Options::decode, with the previewer's stop() for its stop.
Export void decode(Previewer &previewer, WindowHost &host, PreviewPane &pane, const Lifetime &owner,
                   std::string path, Decoding decoding, uint64_t request);

// Decodes `path` with `previewer` for the host's window as decode() does, without giving it to a
// pane: for a viewer decoding the file it shows next while it shows another. The helper waits,
// neither playing nor giving frames, until present() gives its answer to a pane.
Export base::Async<Preview> decodeAhead(Previewer &previewer, WindowHost &host, std::string path,
                                        Decoding decoding);

// Gives `preview`, the answer to the decode `previewer` made last with decodeAhead(), to the pane
// as the answer to its `request`, as a host's asynchronous work, and goes on as decode() does.
Export void present(Previewer &previewer, WindowHost &host, PreviewPane &pane,
                    const Lifetime &owner, uint64_t request, Preview preview);

// Does what a person asked of what the decode `request` answered with `previewer`, as a host's
// asynchronous work, and gives the answer to the pane unless `owner` has been canceled: a page to
// paged(), or a recording that cannot play to played(). Where a recording has got to reaches the
// pane through decode(), which follows it. For PreviewPane::Options::ask.
Export void ask(Previewer &previewer, WindowHost &host, PreviewPane &pane, const Lifetime &owner,
                uint64_t request, Asking asking);
} // namespace desktop::ui::files
