#pragma once
#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <desktop/export.h>
#include <memory>
#include <string>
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
inline constexpr const char *kPreviewerProgram = "/Desktop/Apps/Previewer";
inline constexpr uint32_t kPreviewStartupHandle = 1;

// The most text a preview shows: the start of a file holding more.
inline constexpr size_t kLargestPreviewText = 1u << 20;

// Decodes pictures and reads text, one file at a time, each in Previewer started restricted to
// reading that one file, with no other service, so that what a file does to the decoder reaches
// nothing else. A helper that has not answered within kTimeout is ended. Belongs to the executor's
// thread; stop it before the executor drains.
class Export Previewer {
public:
  static constexpr uint64_t kTimeout = 10000000; // microseconds

  explicit Previewer(base::Executor &executor);
  ~Previewer();
  Previewer(const Previewer &) = delete;
  Previewer &operator=(const Previewer &) = delete;

  // Decodes the picture at `path`, an absolute path, to no more than `width` by `height` pixels,
  // keeping its proportions, or reads the text it holds. Ends the decode under way, if there is
  // one, which answers Stopped.
  base::Async<Preview> decode(std::string path, uint32_t width, uint32_t height);

  // Ends the decode under way, which answers Stopped promptly.
  void stop();

private:
  struct Running;
  base::Executor &executor_;
  std::shared_ptr<Running> running_;
  uint64_t generation_ = 0;
};

// Decodes `path` with `previewer` as a host's asynchronous work, so the host draws the picture when
// it arrives, and gives it to the window's decoded() unless `owner` has been canceled. For
// PreviewWindow::Options::decode, with the previewer's stop() for its stop.
Export void decode(Previewer &previewer, WindowHost &host, PreviewWindow &window,
                   const Lifetime &owner, std::string path, uint32_t width, uint32_t height,
                   uint64_t request);
} // namespace desktop::ui::files
