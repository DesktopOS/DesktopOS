#pragma once
#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <desktop/export.h>
#include <memory>
#include <string>

// Decoding pictures for a preview in a helper rather than in the program showing it, which may see
// every file a person has: the Files application and the Open service, whose file dialogs show
// previews too. See library/ui/files.md#previews.
namespace desktop::ui::files {

// Where the helper is installed, and the startup handle it is given its request on, one message
// written before it starts, and answers on.
inline constexpr const char *kPreviewerProgram = "/Desktop/Apps/Previewer";
inline constexpr uint32_t kPreviewStartupHandle = 1;

// A picture decoded for a preview, or why there is none.
struct Preview {
  enum class Status : uint8_t {
    Decoded,
    Missing,  // The file is not there, or is not a plain file.
    Unknown,  // It is not a picture in a format the system decodes.
    TooLarge, // It is a picture too large to decode whole.
    Failed,   // It would not decode, or the helper failed or took too long.
    Stopped,  // Another decode, or stopping, ended this one first.
  };
  Status status = Status::Failed;

  // The format, as a person names it, such as "PNG" or "JPEG", or empty when it is not known.
  std::string format;

  // The picture's own size, upright, in pixels, which `image` may be smaller than.
  uint32_t width = 0, height = 0;

  // The pixels, upright and no larger than asked for, while Decoded.
  sk_sp<SkImage> image;
};

// Decodes pictures, one at a time, each in Previewer started restricted to reading that one file,
// with no other service, so that what a file does to the decoder reaches nothing else. A helper
// that has not answered within kTimeout is ended. Belongs to the executor's thread; stop it before
// the executor drains.
class Export Previewer {
public:
  static constexpr uint64_t kTimeout = 10000000; // microseconds

  explicit Previewer(base::Executor &executor);
  ~Previewer();
  Previewer(const Previewer &) = delete;
  Previewer &operator=(const Previewer &) = delete;

  // Decodes the picture at `path`, an absolute path, to no more than `width` by `height` pixels,
  // keeping its proportions. Ends the decode under way, if there is one, which answers Stopped.
  base::Async<Preview> decode(std::string path, uint32_t width, uint32_t height);

  // Ends the decode under way, which answers Stopped promptly.
  void stop();

private:
  struct Running;
  base::Executor &executor_;
  std::shared_ptr<Running> running_;
  uint64_t generation_ = 0;
};
} // namespace desktop::ui::files
