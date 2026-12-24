#include "extensions.h"
#include "include/core/SkColorSpace.h"
#include "previewer.h"
#include <algorithm>
#include <base/log.h>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <drawing/cube.h>
#include <drawing/tone.h>
#include <limits>
#include <new>
#include <unistd.h>

// Films and recordings kept in the containers the media engine reads (library/media/README.md):
// a recording's sound for the Player, and a film's pictures, decoded on a thread of their own and
// committed to the surface the program presents it on as the clock reaches each. See
// library/ui/files.md#films.
namespace desktop::ui::files::previewer {
namespace {

// How many pictures are decoded ahead of the one shown.
constexpr size_t kAhead = 3;

// A picture this close before the time a seek goes to is the one it shows.
constexpr media::Time kNear = 20000;

// How often, as a film plays, the program hears where it has got to, in microseconds.
constexpr media::Time kReportEvery = 250000;

// How often a playing film's clock is looked at, for where it has got to and whether it has ended.
constexpr auto kWatchEvery = std::chrono::milliseconds(100);

// How many packets in a row a decoder on the GPU may take without giving a picture, before it has
// drawn one, until it is taken to have failed.
constexpr int kMostSilent = 128;

// The longest a playing film goes without a picture drawn while decoding is behind its clock and
// leaves the pictures it has passed undrawn.
constexpr auto kLongestUndrawn = std::chrono::milliseconds(250);

// The time between pictures taken until two have been decoded: 30 a second.
constexpr media::Time kFirstInterval = 33333;

// A sound track's samples, decoded a packet at a time, as the Player reads them: one or two
// channels, its decoder's, with the samples the stream says come before the presentation dropped.
class ContainerSound : public Decoder {
public:
  ContainerSound(std::shared_ptr<media::Container> container, size_t track,
                 std::unique_ptr<media::AudioDecoder> decoder)
      : container_(std::move(container)), decoder_(std::move(decoder)),
        cursor_(container_->cursor(track)) {
    const auto &about = container_->tracks[track];
    duration_ = about.duration ? about.duration : container_->duration;
    format = media::nameOf(about.codec);
  }

  // Decodes until it has samples, which say the rate and channels the stream decodes to.
  bool prime() {
    skip_ = decoder_->delay;
    for (int packets = 0; packets < 64 && pending_.empty(); ++packets) {
      if (!fill()) {
        break;
      }
    }
    rate = decoder_->rate;
    channels = decoder_->channels;
    if (rate == 0 || channels == 0 || channels > 2) {
      return false;
    }
    frames = static_cast<uint64_t>(duration_) * rate / 1000000;
    return true;
  }

  size_t read(int16_t *into, size_t count) override {
    size_t given = 0;
    while (given < count) {
      auto left = (pending_.size() - at_) / channels;
      if (left == 0) {
        pending_.clear();
        at_ = 0;
        if (!fill()) {
          break;
        }
        continue;
      }
      auto taken = std::min(left, count - given);
      std::memcpy(into + given * channels, pending_.data() + at_, taken * channels * 2);
      at_ += taken * channels;
      given += taken;
    }
    return given;
  }

  bool seek(uint64_t frame) override {
    auto time = static_cast<media::Time>(frame * 1000000 / rate);
    auto start = cursor_->seek(time);
    decoder_->reset();
    pending_.clear();
    at_ = 0;
    // The packet it goes to begins before the time asked for; what comes between is dropped.
    skip_ = time > start ? static_cast<uint64_t>(time - start) * rate / 1000000 : 0;
    return true;
  }

private:
  // The next packet's samples, as many channels as were first decoded, less any to skip; false at
  // the end.
  bool fill() {
    media::Packet packet;
    if (!cursor_->next(packet)) {
      return false;
    }
    std::vector<int16_t> decoded;
    if (!decoder_->decode(packet, decoded) || decoder_->channels == 0) {
      return true;
    }
    auto has = decoder_->channels;
    auto wants = channels ? channels : has;
    auto count = decoded.size() / has;
    pending_.reserve(count * wants);
    for (size_t frame = 0; frame < count; ++frame) {
      const auto *samples = decoded.data() + frame * has;
      if (wants == has) {
        pending_.insert(pending_.end(), samples, samples + has);
      } else if (wants == 1) {
        pending_.push_back(static_cast<int16_t>((samples[0] + samples[1]) / 2));
      } else {
        pending_.push_back(samples[0]);
        pending_.push_back(samples[0]);
      }
    }
    auto dropped = std::min<uint64_t>(skip_, count);
    skip_ -= dropped;
    pending_.erase(pending_.begin(), pending_.begin() + static_cast<ptrdiff_t>(dropped * wants));
    return true;
  }

  std::shared_ptr<media::Container> container_;
  std::unique_ptr<media::AudioDecoder> decoder_;
  std::unique_ptr<media::Cursor> cursor_;
  media::Time duration_ = 0;
  std::vector<int16_t> pending_;
  size_t at_ = 0;
  uint64_t skip_ = 0;
};

// How a picture goes to the surface as its samples, which a 4:2:0 one not turned does, as its
// matrix and range say, guessing BT.601 below 720 lines and BT.709 at or above where it names none,
// as media::draw() does; or nothing, to be drawn into pixels.
std::optional<window::Samples> samplesOf(const media::Picture &picture, int rotation) {
  if (rotation != 0 || picture.chroma != media::Picture::Chroma::kHalf420) {
    return std::nullopt;
  }
  window::Samples samples;
  samples.fullRange = picture.color.fullRange;
  samples.tenBits = picture.depth > 8;
  auto matrix = picture.color.matrix;
  if (matrix == 5 || matrix == 6 || (matrix == media::Color::kUnsaid && picture.height < 720)) {
    samples.matrix = window::Samples::Matrix::kBt601;
  } else if (matrix == 9 || matrix == 10) {
    samples.matrix = window::Samples::Matrix::kBt2020;
  }
  return samples;
}

// What a picture's colors are in, as its samples are and the pixels media::draw() makes of them:
// a standard space's primaries with sRGB's curve, which every ordinary one's is taken as, or PQ's
// or HLG's and the brightest its pictures get, 0 where they do not say. BT.2020's primaries go
// without saying with its matrix or an HDR curve, and BT.709's, which are sRGB's, with the rest.
struct Colors {
  window::Window::Color primaries = window::Window::Color::kSrgb;
  uint8_t curve = 0;
  float peak = 0;
  bool operator==(const Colors &) const = default;

  explicit Colors(const media::Color &color = {}) {
    if (color.hdr()) {
      curve = color.transfer;
      // HLG's is graded for a display, which its metadata does not say.
      peak = curve == media::Color::kPq ? color.peak : 0;
    }
    auto wide = color.hdr() || color.matrix == 9 || color.matrix == 10;
    if (color.primaries == 9 || (color.primaries == media::Color::kUnsaid && wide)) {
      primaries = window::Window::Color::kBt2020;
    } else if (color.primaries == 11 || color.primaries == 12) {
      primaries = window::Window::Color::kDisplayP3;
    }
  }
};

base::Async<bool> describe(window::Window &surface, Colors colors) {
  if (!colors.curve) {
    co_return co_await surface.setColor(colors.primaries);
  }
  using Hdr = window::Window::Hdr;
  Hdr hdr;
  hdr.curve = colors.curve == media::Color::kHlg ? Hdr::Curve::kHlg : Hdr::Curve::kPq;
  hdr.peak = colors.peak;
  co_return co_await surface.setColor(colors.primaries, hdr);
}

// Converts opaque pixels in `colors` to sRGB, as the compositor converts what is committed to the
// surface for a display of it.
void toSrgb(const Colors &colors, uint32_t *pixels, size_t count) {
  if (colors == Colors()) {
    return;
  }
  auto peak = colors.peak != 0 ? colors.peak : drawing::kUsualPeak;
  auto curve = !colors.curve                        ? SkNamedTransferFn::kSRGB
               : colors.curve == media::Color::kHlg ? drawing::hlgCurve(peak)
                                                    : drawing::pqCurve();
  auto gamut = colors.primaries == window::Window::Color::kBt2020      ? SkNamedGamut::kRec2020
               : colors.primaries == window::Window::Color::kDisplayP3 ? SkNamedGamut::kDisplayP3
                                                                       : SkNamedGamut::kSRGB;
  auto cube = drawing::Cube::make(
      SkColorSpace::MakeRGB(curve, gamut),
      colors.curve ? drawing::toneMap(peak / drawing::kReferenceWhite) : nullptr, nullptr);
  if (cube) {
    cube->apply(pixels, count);
  }
}

// The bytes a row of a picture kept for the surface takes: of its luma and chroma for samples,
// as narrow as they can be, and of its pixels otherwise, with no chroma.
template <typename Shown> std::pair<uint32_t, uint32_t> stridesOf(const Shown &shown) {
  if (!shown.samples) {
    return {shown.width * 4, 0};
  }
  auto bytes = shown.samples->tenBits ? 2u : 1u;
  return {shown.width * bytes, (shown.width + 1) / 2 * 2 * bytes};
}

media::Time since(base::Deadline then) {
  return std::chrono::duration_cast<std::chrono::microseconds>(base::MonotonicClock::now() - then)
      .count();
}
} // namespace

std::unique_ptr<Decoder> openContainerSound(std::shared_ptr<media::Container> container,
                                            size_t track) {
  if (track >= container->tracks.size()) {
    return nullptr;
  }
  auto decoder = media::openAudio(container->tracks[track]);
  if (!decoder) {
    decoder = openExtensionAudio(container->tracks[track]);
  }
  if (!decoder) {
    return nullptr;
  }
  auto sound = std::make_unique<ContainerSound>(std::move(container), track, std::move(decoder));
  if (!sound->prime()) {
    return nullptr;
  }
  return sound;
}

Movie::Movie(base::Executor &executor, std::shared_ptr<media::Container> container, size_t track,
             std::unique_ptr<media::VideoDecoder> decoder, std::unique_ptr<Player> sound)
    : executor_(executor), container_(std::move(container)), track_(track),
      cursor_(container_->cursor(track)), decoder_(std::move(decoder)), sound_(std::move(sound)) {
  const auto &about = container_->tracks[track_];
  rotation_ = about.rotation;
  // The film's, which its sound may make longer than its pictures.
  length_ = container_->duration ? container_->duration : about.duration;
}

Movie::~Movie() { stop(); }

::PreviewStatus Movie::open(const Asked &asked, ::Preview::OpenResults::Builder answer,
                            Pages &pages) {
  // The first picture, which a few packets may come before.
  media::Picture picture;
  auto found = false;
  for (int packets = 0; packets < 512 && !found; ++packets) {
    media::Packet packet;
    if (!cursor_->next(packet)) {
      decoder_->drain();
      found = decoder_->receive(picture);
      break;
    }
    decoder_->send(packet);
    found = decoder_->receive(picture);
  }
  if (!found) {
    return ::PreviewStatus::FAILED;
  }

  auto turned = rotation_ == 90 || rotation_ == 270;
  auto width = turned ? picture.height : picture.width;
  auto height = turned ? picture.width : picture.height;
  filmWidth_ = width;
  filmHeight_ = height;
  answer.setWidth(width);
  answer.setHeight(height);
  // As large as fits what was asked for, and no larger than it is.
  auto shrink = std::min(
      {1.0, static_cast<double>(asked.width) / width, static_cast<double>(asked.height) / height});
  auto across =
      std::clamp(static_cast<int>(std::lround(width * shrink)), 1, static_cast<int>(asked.width));
  auto down =
      std::clamp(static_cast<int>(std::lround(height * shrink)), 1, static_cast<int>(asked.height));
  given_ = SkImageInfo::MakeN32Premul(across, down, SkColorSpace::MakeSRGB());
  if (!pages.make(given_.computeMinByteSize())) {
    return ::PreviewStatus::TOO_LARGE;
  }
  auto *drawn = reinterpret_cast<uint32_t *>(pages.address);
  media::draw(picture, rotation_, drawn, given_.width(), given_.height(), given_.minRowBytes());
  toSrgb(Colors(picture.color), drawn,
         static_cast<size_t>(given_.width()) * static_cast<size_t>(given_.height()));
  setPixels(answer.initPixels());
  answer.setKind(::PreviewKind::VIDEO);
  answer.setLength(length());
  last_ = produced_ = picture.pts;

  decoding_ = std::thread([this] { decode(); });
  return ::PreviewStatus::DECODED;
}

void Movie::setPixels(::PreviewPixels::Builder into) const { previewer::setPixels(into, given_); }

// The decoding thread: keeps kAhead pictures drawn for the surface and waiting, and starts again
// where a seek says, giving at once the key picture it begins with and the one at the time it goes
// to. It changes to a decoder on the GPU when one arrives, going on from the last picture it gave,
// and back to the software decoder if that fails before drawing a picture.
//
// A picture the clock has passed, so that the next is due too, is decoded but not drawn, since
// take() would give way to the next one anyway: decoding that falls behind the clock catches up by
// drawing less, a paused film stops at the picture where it paused, and one that ended shows its
// last. While it plays, one is still drawn every kLongestUndrawn.
void Movie::decode() {
  uint64_t seeks = 0;
  auto skipBefore = std::numeric_limits<media::Time>::min();
  bool drained = false, showKey = false, showTarget = false;
  // The time between the last two pictures, and the last one's, which say when the next is due;
  // and when a picture was last drawn.
  auto interval = kFirstInterval;
  std::optional<media::Time> previous;
  auto drawn = base::MonotonicClock::now();
  // Whether the clock has passed the picture after one presented at `pts`.
  auto passed = [&](media::Time pts) {
    Paced paced;
    {
      std::lock_guard guard(pacedLock_);
      paced = paced_;
    }
    auto now = paced.anchored + (paced.playing ? since(paced.since) : 0);
    if (pts + interval > now) {
      return false;
    }
    return !paced.playing || base::MonotonicClock::now() - drawn < kLongestUndrawn;
  };
  // Whether the decoder is the GPU's, which has yet to draw a picture, and how many packets it has
  // taken since it last gave one.
  auto trying = false;
  auto silent = 0;
  // Goes on from the picture after the last given, with `decoder`.
  auto resume = [&](std::unique_ptr<media::VideoDecoder> decoder) {
    decoder_ = std::move(decoder);
    decoder_->reset();
    cursor_->seek(produced_);
    skipBefore = produced_ + 1;
    drained = showKey = showTarget = false;
  };
  auto fallBack = [&] {
    trying = false;
    resume(std::move(software_));
    std::lock_guard guard(lock_);
    decoded_ = false;
  };
  for (;;) {
    // A decoder whose pictures shared are all held decodes no more until one is let go.
    auto full = decoder_->full();
    std::unique_lock held(lock_);
    room_.wait(held, [&] {
      return stopping_ || seeking_ || arriving_ ||
             (shown_.size() < kAhead && !decoded_ && (!full || letGo_));
    });
    letGo_ = false;
    if (stopping_) {
      return;
    }
    if (seeking_) {
      auto target = *seeking_;
      seeking_.reset();
      seeks = seeks_;
      held.unlock();
      cursor_->seek(target);
      decoder_->reset();
      skipBefore = target - kNear;
      // Where a decoder changed to now goes on from, until a picture is given.
      produced_ = skipBefore - 1;
      drained = false;
      showKey = showTarget = true;
      previous.reset();
      continue;
    }
    if (arriving_) {
      auto arriving = std::move(arriving_);
      decoded_ = false;
      held.unlock();
      software_ = std::move(decoder_);
      trying = true;
      silent = 0;
      resume(std::move(arriving));
      continue;
    }
    held.unlock();

    // A full decoder takes nothing more, and goes on with the stream it holds as pictures are
    // received.
    full = decoder_->full();
    media::Packet packet;
    if (!full && cursor_->next(packet)) {
      if (!decoder_->send(packet) && trying) {
        fallBack();
        continue;
      }
      if (trying && ++silent > kMostSilent) {
        fallBack();
        continue;
      }
    } else if (!full && !drained) {
      decoder_->drain();
      drained = true;
    }
    auto gave = false, failed = false;
    media::Picture picture;
    while (decoder_->receive(picture)) {
      gave = true;
      silent = 0;
      if (previous && picture.pts > *previous && picture.pts - *previous < 1000000) {
        interval = picture.pts - *previous;
      }
      previous = picture.pts;
      auto reached = picture.pts >= skipBefore;
      if (!reached && !showKey) {
        continue;
      }
      Shown shown;
      shown.pts = picture.pts;
      shown.color = picture.color;
      shown.now = showKey || (reached && showTarget);
      // A decoder on the GPU draws each until one shows it works.
      if (!shown.now && !trying && passed(picture.pts)) {
        std::lock_guard guard(lock_);
        if (seeks != seeks_) {
          break;
        }
        produced_ = picture.pts;
        continue;
      }
      // A 4:2:0 picture not turned goes to the surface as its samples, at its own size, which the
      // compositor makes colors of and scales as it draws them: where the GPU decoded them, while
      // the surface takes them so, and copied otherwise into memory kept from earlier pictures.
      // Any other is drawn into pixels: one decoded on the GPU at the surface's size, or the first
      // picture's until it has one, as the GPU scales it while making its colors; one decoded on
      // the processor at its own, where drawing it takes no scaling arithmetic.
      shown.samples = samplesOf(picture, rotation_);
      auto sharing = false;
      {
        std::lock_guard guard(lock_);
        sharing = sharing_;
      }
      if (shown.samples && sharing) {
        shown.shared = media::shareSamples(picture);
      }
      auto drew = static_cast<bool>(shown.shared);
      if (shown.shared) {
        shown.width = picture.width;
        shown.height = picture.height;
      } else {
        {
          std::lock_guard guard(lock_);
          if (shown.samples || !picture.frame) {
            shown.width = shown.samples ? picture.width : filmWidth_;
            shown.height = shown.samples ? picture.height : filmHeight_;
          } else {
            shown.width = targetWidth_ ? targetWidth_ : static_cast<uint32_t>(given_.width());
            shown.height = targetHeight_ ? targetHeight_ : static_cast<uint32_t>(given_.height());
          }
          if (!spare_.empty()) {
            shown.pixels = std::move(spare_.back());
            spare_.pop_back();
          }
        }
        auto [lumaStride, chromaStride] = stridesOf(shown);
        auto bytes = shown.samples
                         ? static_cast<size_t>(lumaStride) * shown.height +
                               static_cast<size_t>(chromaStride) * ((shown.height + 1) / 2)
                         : static_cast<size_t>(shown.width) * shown.height * 4;
        auto size = (bytes + 3) / 4;
        if (shown.pixels.size < size) {
          shown.pixels.data.reset(new (std::nothrow) uint32_t[size]);
          shown.pixels.size = shown.pixels.data ? size : 0;
        }
        if (!shown.pixels.data) {
          continue;
        }
        auto *luma = reinterpret_cast<uint8_t *>(shown.pixels.data.get());
        drew = shown.samples
                   ? media::copySamples(picture, luma, lumaStride,
                                        luma + static_cast<size_t>(lumaStride) * shown.height,
                                        chromaStride)
                   : media::draw(picture, rotation_, shown.pixels.data.get(), shown.width,
                                 shown.height, static_cast<size_t>(shown.width) * sizeof(uint32_t));
      }
      if (!drew) {
        failed = trying;
        if (failed) {
          break;
        }
        continue;
      }
      // The GPU's decoder works: the software one goes, with the memory it holds.
      if (trying) {
        trying = false;
        software_.reset();
      }
      showKey = false;
      showTarget = showTarget && !reached;
      drawn = base::MonotonicClock::now();
      std::lock_guard guard(lock_);
      if (seeks != seeks_) {
        break;
      }
      produced_ = shown.pts;
      shown_.push_back(std::move(shown));
      wake_.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
    }
    if (failed) {
      fallBack();
      continue;
    }
    if (drained && !gave && !decoder_->full()) {
      if (trying) {
        // It ended without drawing a picture past the last given: nothing is lost by keeping it.
        trying = false;
        software_.reset();
      }
      std::lock_guard guard(lock_);
      if (seeks == seeks_) {
        decoded_ = true;
        wake_.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
      }
    }
  }
}

// Opens a decoder on the GPU for the film, on a thread of its own, since that loads the driver, and
// hands it to the decoding thread. Where there is none, as without a GPU this helper may use, the
// software decoder goes on.
void Movie::openHardware() {
  opening_ = std::thread([this] {
    auto decoder = media::openHardwareVideo(container_->tracks[track_]);
    if (!decoder) {
      return;
    }
    std::lock_guard guard(lock_);
    if (!stopping_) {
      arriving_ = std::move(decoder);
      room_.notify_one();
    }
  });
}

base::Async<bool> Movie::present(base::Channel surface) {
  auto window = std::make_shared<window::Window>(executor_);
  if (!co_await window->attach(std::move(surface))) {
    co_return false;
  }
  // One shown on before, in a window the picture has left, goes. This one may take pictures where
  // the GPU decoded them, if the last could not.
  if (surface_) {
    surface_->stop();
  }
  {
    std::lock_guard guard(lock_);
    sharing_ = true;
  }
  // Those drawn already, at the first picture's size, are shown at it, the compositor scaling
  // them.
  surface_ = window;
  if (std::exchange(showing_, false)) {
    changed();
  }
  retarget();
  executor_.spawn(presenting(window));
  executor_.spawn(following(window));
  co_return true;
}

void Movie::retarget() {
  const auto &configuration = surface_->configuration();
  auto width = configuration.pixelWidth();
  auto height = configuration.pixelHeight();
  uint32_t across = 0, down = 0;
  if (width && height && filmWidth_ && filmHeight_) {
    auto shrink = std::min(
        {1.0, static_cast<double>(width) / filmWidth_, static_cast<double>(height) / filmHeight_});
    across = std::clamp(static_cast<uint32_t>(std::lround(filmWidth_ * shrink)), 1u, width);
    down = std::clamp(static_cast<uint32_t>(std::lround(filmHeight_ * shrink)), 1u, height);
  }
  std::lock_guard guard(lock_);
  targetWidth_ = across;
  targetHeight_ = down;
}

base::Task Movie::presenting(std::shared_ptr<window::Window> surface) {
  // Buffers of the surface attached to the memory a decoder on the GPU decodes into, each with the
  // memory it was attached for, which has gone once that expires, and when it was last shown; and
  // the pictures shared that the surface shows, or is to, by buffer, until the compositor stops
  // reading them.
  struct Attachment {
    std::weak_ptr<const void> memory;
    uint32_t buffer = 0;
    uint64_t used = 0;
  };
  std::vector<Attachment> attachments;
  std::vector<std::pair<uint32_t, std::shared_ptr<const media::SharedSamples>>> held;
  uint64_t shows = 0;
  // Lets the decoder have back the pictures whose buffers the compositor has stopped reading.
  auto letGo = [&] {
    auto released = surface->released();
    auto before = held.size();
    std::erase_if(held, [&released](const auto &each) {
      return std::ranges::find(released, each.first) != released.end();
    });
    if (held.size() != before) {
      std::lock_guard guard(lock_);
      letGo_ = true;
      room_.notify_one();
    }
  };
  auto shownBy = [&held](uint32_t buffer) {
    return std::ranges::any_of(held, [buffer](const auto &each) { return each.first == buffer; });
  };

  // What the surface's pictures are said to be, which each committed from then on is.
  Colors described;

  while (surface->valid()) {
    Shown shown;
    if (co_await take(shown) != ::PreviewStatus::DECODED) {
      break;
    }
    if (Colors colors(shown.color); colors != described) {
      if (!(co_await describe(*surface, colors))) {
        break;
      }
      described = colors;
    }
    window::Rectangle all{0, 0, shown.width, shown.height};

    // Samples where the GPU decoded them are shown from there: through the buffer attached to
    // that memory, attached the first time a picture is decoded into it.
    if (shown.shared) {
      auto sharing = false;
      {
        std::lock_guard guard(lock_);
        sharing = sharing_;
      }
      uint32_t buffer = 0;
      auto memory = shown.shared->memory();
      for (auto &attached : attachments) {
        if (attached.memory.lock() == memory) {
          buffer = attached.buffer;
          attached.used = ++shows;
        }
      }
      if (!buffer && sharing) {
        // Buffers of memory gone since go first, and failing room for another, the one shown
        // least recently.
        for (size_t index = 0; index < attachments.size();) {
          if (attachments[index].memory.expired() && !shownBy(attachments[index].buffer) &&
              co_await surface->release(attachments[index].buffer)) {
            attachments.erase(attachments.begin() + static_cast<ptrdiff_t>(index));
          } else {
            ++index;
          }
        }
        media::SampleLayout layout;
        std::string why;
        auto descriptor = shown.shared->exportMemory(layout, why);
        auto error = SystemCallError::kInvalid;
        for (int tries = 0; descriptor >= 0 && !buffer && tries < 2; ++tries) {
          window::GpuSamples given{shown.width,    shown.height,        layout.offset,
                                   layout.stride,  layout.chromaOffset, layout.chromaStride,
                                   *shown.samples, layout.chromaMemory, layout.modifier};
          buffer = co_await surface->attachSamples(descriptor, given, &error);
          if (buffer || error != SystemCallError::kNoMemory) {
            break;
          }
          auto oldest = attachments.end();
          for (auto at = attachments.begin(); at != attachments.end(); ++at) {
            if (!shownBy(at->buffer) && (oldest == attachments.end() || at->used < oldest->used)) {
              oldest = at;
            }
          }
          if (oldest == attachments.end() || !(co_await surface->release(oldest->buffer))) {
            break;
          }
          attachments.erase(oldest);
        }
        if (descriptor >= 0) {
          ::close(descriptor);
        }
        if (layout.chromaMemory >= 0) {
          ::close(layout.chromaMemory);
        }
        if (buffer) {
          attachments.push_back({memory, buffer, ++shows});
        } else if (error != SystemCallError::kNoMemory) {
          // Where the compositor composes on the CPU, or cannot sample this memory, the rest are
          // copied; this one is copied below.
          if (error != SystemCallError::kNoCall) {
            if (descriptor >= 0) {
              why = "the compositor refused them, with error " +
                    std::to_string(static_cast<int>(error));
            }
            base::logWarning("Pictures decoded on the GPU cannot be shown where they lie: %s. "
                             "Copying them.",
                             why.c_str());
          }
          std::lock_guard guard(lock_);
          sharing_ = false;
        }
      }
      if (buffer) {
        held.emplace_back(buffer, std::move(shown.shared));
        auto shownNow = co_await surface->commit(buffer, &all, 1);
        letGo();
        if (shownNow == window::CommitResult::kFailed) {
          break;
        }
        shownOn(*surface);
        continue;
      }
    }

    auto frame = shown.samples
                     ? co_await surface->acquire(shown.width, shown.height, *shown.samples)
                     : co_await surface->acquire(shown.width, shown.height);
    if (!frame.valid()) {
      break;
    }
    const auto *from = reinterpret_cast<const uint8_t *>(shown.pixels.data.get());
    auto [lumaStride, chromaStride] = stridesOf(shown);
    if (shown.shared) {
      auto planes = frame.planes();
      (void)shown.shared->copy(planes.luma, planes.lumaStride, planes.chroma, planes.chromaStride);
    } else if (shown.samples) {
      auto planes = frame.planes();
      for (uint32_t row = 0; row < shown.height; ++row) {
        std::memcpy(planes.luma + static_cast<size_t>(row) * planes.lumaStride,
                    from + static_cast<size_t>(row) * lumaStride, lumaStride);
      }
      from += static_cast<size_t>(lumaStride) * shown.height;
      for (uint32_t row = 0; row < (shown.height + 1) / 2; ++row) {
        std::memcpy(planes.chroma + static_cast<size_t>(row) * planes.chromaStride,
                    from + static_cast<size_t>(row) * chromaStride, chromaStride);
      }
    } else {
      auto into = frame.surface();
      for (uint32_t row = 0; row < shown.height; ++row) {
        std::memcpy(into.rowAt(row), from + static_cast<size_t>(row) * shown.width * 4,
                    shown.width * sizeof(uint32_t));
      }
    }
    {
      std::lock_guard guard(lock_);
      recycle(shown);
      room_.notify_one();
    }
    auto committed = co_await surface->commit(std::move(frame), &all, 1);
    letGo();
    if (committed == window::CommitResult::kFailed) {
      break;
    }
    shownOn(*surface);
  }
  // The surface shown on went, as its window did, and its buffers with it.
  held.clear();
  {
    std::lock_guard guard(lock_);
    letGo_ = true;
    room_.notify_one();
  }
  if (surface == surface_) {
    surface_.reset();
    if (std::exchange(showing_, false)) {
      changed();
    }
  }
}

void Movie::shownOn(const window::Window &surface) {
  if (&surface == surface_.get() && !showing_) {
    showing_ = true;
    changed();
  }
}

base::Task Movie::following(std::shared_ptr<window::Window> surface) {
  while (co_await surface->reconfigured()) {
    if (surface == surface_) {
      retarget();
    }
  }
}

void Movie::anchor(media::Time time) {
  anchored_ = time;
  since_ = base::MonotonicClock::now();
  publish();
}

void Movie::publish() {
  std::lock_guard guard(pacedLock_);
  paced_ = {.playing = playing_, .anchored = anchored_, .since = since_};
}

// Where the film has got to: the sound's position while it plays, once it has caught up with a
// seek, and otherwise the time it was anchored at and how long it has played since.
media::Time Movie::clock() {
  if (!playing_) {
    return anchored_;
  }
  if (sound_ && sounding_) {
    if (auto position = sound_->position()) {
      if (!soundSeek_ || std::abs(*position - *soundSeek_) < 300000) {
        soundSeek_.reset();
        anchor(*position);
        return *position;
      }
    }
  }
  return anchored_ + since(since_);
}

void Movie::recycle(Shown &shown) {
  if (shown.pixels.data && spare_.size() <= kAhead) {
    spare_.push_back(std::move(shown.pixels));
  }
  if (shown.shared) {
    shown.shared.reset();
    letGo_ = true;
  }
}

base::Async<::PreviewStatus> Movie::take(Shown &shown) {
  for (;;) {
    std::unique_lock held(lock_);
    if (stopping_) {
      co_return ::PreviewStatus::FAILED;
    }
    // The clock stands still while the film is paused or has ended, when the pictures up to it,
    // such as the last ones of a film that ended before they were decoded, are still given.
    auto now = clock();
    // A picture the clock has passed gives way to the next when that is due too.
    while (shown_.size() >= 2 && !shown_[0].now && !shown_[1].now && shown_[1].pts <= now) {
      recycle(shown_.front());
      shown_.pop_front();
      room_.notify_one();
    }
    if (!shown_.empty() && (shown_.front().now || shown_.front().pts <= now)) {
      shown = std::move(shown_.front());
      shown_.pop_front();
      room_.notify_one();
      held.unlock();
      last_ = std::max(last_, shown.pts);
      co_return ::PreviewStatus::DECODED;
    }
    auto deadline = base::kForever;
    if (playing_ && !shown_.empty()) {
      deadline = base::deadlineAfter(
          std::chrono::microseconds(std::max<media::Time>(0, shown_.front().pts - now)));
    }
    wake_.set(deadline);
    held.unlock();
    (void)co_await base::Awaitable(executor_, wake_.handle());
  }
}

// While it plays, says where it has got to every kReportEvery and ends it at its end: once its
// length has passed, or its pictures have all been given and the last one's time has, and its
// sound, if it plays, has ended. Whether or not a surface shows the pictures.
base::Task Movie::watch() {
  watching_ = true;
  while (playing_ && !stopping_) {
    auto now = clock();
    if (std::abs(now - reported_) >= kReportEvery) {
      reported_ = now;
      changed();
    }
    bool given;
    {
      std::lock_guard guard(lock_);
      given = decoded_ && shown_.empty();
    }
    auto sounding = sound_ && sounding_ && !sound_->ended();
    if (!sounding && (now >= length_ || (given && now >= last_))) {
      playing_ = false;
      ended_ = true;
      anchor(std::min(std::max(last_, now), std::max<media::Time>(length_, 0)));
      if (sound_) {
        sound_->pause();
      }
      changed();
      break;
    }
    tick_.set(base::deadlineAfter(kWatchEvery));
    (void)co_await base::Awaitable(executor_, tick_.handle());
  }
  watching_ = false;
}

base::Async<bool> Movie::play() {
  if (playing_) {
    co_return true;
  }
  if (ended_) {
    seek(0);
  }
  playing_ = true;
  ended_ = false;
  anchor(anchored_);
  // The GPU is opened only for a film that plays, and so is shown, not for one decoded ahead.
  if (!opened_) {
    opened_ = true;
    openHardware();
  }
  changed();
  if (!watching_) {
    executor_.spawn(watch());
  }
  {
    std::lock_guard guard(lock_);
    wake_.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
  }
  // Silently where there is no output to play the sound on.
  sounding_ = false;
  if (sound_) {
    auto sounding = co_await sound_->play();
    sounding_ = sounding && playing_;
    if (sounding && !playing_) {
      sound_->pause();
    }
  }
  co_return true;
}

void Movie::pause() {
  if (!playing_) {
    return;
  }
  anchor(clock());
  playing_ = false;
  publish();
  if (sound_) {
    sound_->pause();
  }
  changed();
  std::lock_guard guard(lock_);
  wake_.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
}

base::Async<bool> Movie::volume(float percent) {
  if (!sound_) {
    co_return false;
  }
  co_return co_await sound_->volume(percent);
}

void Movie::seek(uint64_t milliseconds) {
  auto target = std::clamp<media::Time>(static_cast<media::Time>(milliseconds) * 1000, 0,
                                        std::max<media::Time>(length_, 0));
  anchor(target);
  if (sound_) {
    sound_->seek(static_cast<uint64_t>(target / 1000));
    soundSeek_ = target;
  }
  ended_ = false;
  reported_ = target;
  last_ = target;
  {
    std::lock_guard guard(lock_);
    seeking_ = target;
    ++seeks_;
    shown_.clear();
    decoded_ = false;
    room_.notify_one();
    wake_.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
  }
  changed();
}

void Movie::stop() {
  {
    std::lock_guard guard(lock_);
    stopping_ = true;
    room_.notify_all();
    wake_.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
  }
  tick_.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
  if (surface_) {
    surface_->stop();
  }
  if (opening_.joinable()) {
    opening_.join();
  }
  if (decoding_.joinable()) {
    decoding_.join();
  }
  if (sound_) {
    sound_->stop();
  }
}

uint64_t Movie::length() const {
  return static_cast<uint64_t>(std::max<media::Time>(length_, 0) / 1000);
}

void Movie::changed() {
  ++generation_;
  auto waiting = std::move(waiting_);
  waiting_.clear();
  for (auto &context : waiting) {
    answer(context);
  }
}

void Movie::answer(rpc::Preview::PlaybackContext &context) {
  auto results = context.results();
  results.setGeneration(generation_);
  results.setPosition(static_cast<uint64_t>(std::max<media::Time>(clock(), 0) / 1000));
  results.setPlaying(playing_);
  results.setEnded(ended_);
  results.setShowing(showing_);
  context.reply();
}

void Movie::wait(rpc::Preview::PlaybackContext context, uint64_t since) {
  if (since != generation_) {
    answer(context);
    return;
  }
  waiting_.push_back(std::move(context));
}
} // namespace desktop::ui::files::previewer
