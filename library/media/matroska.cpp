#include "bytes.h"
#include "reader.h"
#include "riff.h"
#include <algorithm>
#include <common/webmids.h>
#include <mkvparser/mkvparser.h>
#include <mutex>
#include <string_view>
#include <vector>

// Matroska and WebM files, read with libwebm's mkvparser through a reader of the engine's own.
// Opening reads the headers before the first cluster, the cues where the seek head says they are,
// and the first cluster's place; each later cluster's place is read as a cursor reaches it, and a
// seek goes straight to the cluster a cue names. A cluster's blocks are parsed as a cursor reaches
// them. All of it is under one lock, since the parser keeps what it has parsed in the segment the
// cursors share. See library/media/README.md#containers.
namespace desktop::media {
namespace {

class Reader : public mkvparser::IMkvReader {
public:
  explicit Reader(std::shared_ptr<Source> source) : source_(std::move(source)) {}
  ~Reader() override = default;

  int Read(long long position, long length, unsigned char *into) override {
    if (position < 0 || length < 0) {
      return -1;
    }
    return source_->read(static_cast<uint64_t>(position), into, static_cast<size_t>(length)) ? 0
                                                                                             : -1;
  }

  int Length(long long *total, long long *available) override {
    auto length = static_cast<long long>(source_->length());
    if (total) {
      *total = length;
    }
    if (available) {
      *available = length;
    }
    return 0;
  }

  const std::shared_ptr<Source> &source() const { return source_; }

private:
  std::shared_ptr<Source> source_;
};

// What Matroska's codec identifiers name.
Codec codecOf(std::string_view id) {
  if (id == "V_MPEG4/ISO/AVC") {
    return Codec::kH264;
  }
  if (id == "V_MPEGH/ISO/HEVC") {
    return Codec::kHevc;
  }
  if (id == "V_VP8") {
    return Codec::kVp8;
  }
  if (id == "V_VP9") {
    return Codec::kVp9;
  }
  if (id == "V_AV1") {
    return Codec::kAv1;
  }
  if (id == "A_AAC" || id.starts_with("A_AAC/")) {
    return Codec::kAac;
  }
  if (id == "A_OPUS") {
    return Codec::kOpus;
  }
  if (id == "A_VORBIS") {
    return Codec::kVorbis;
  }
  if (id == "A_FLAC") {
    return Codec::kFlac;
  }
  if (id == "A_MPEG/L3") {
    return Codec::kMp3;
  }
  struct Named {
    std::string_view id;
    Codec codec;
  };
  // Each identifier, or for those ending in a slash, each beginning with it.
  static constexpr Named kNamed[] = {
      {"V_MPEG1", Codec::kMpeg1Video},
      {"V_MPEG2", Codec::kMpeg2Video},
      {"V_MPEG4/ISO/", Codec::kMpeg4Part2},
      {"V_MPEG4/MS/V3", Codec::kMsMpeg4v3},
      {"V_THEORA", Codec::kTheora},
      {"V_PRORES", Codec::kProRes},
      {"V_MJPEG", Codec::kMjpeg},
      {"V_UNCOMPRESSED", Codec::kRawVideo},
      {"A_AC3", Codec::kAc3},
      {"A_AC3/", Codec::kAc3},
      {"A_EAC3", Codec::kEac3},
      {"A_DTS", Codec::kDts},
      {"A_DTS/", Codec::kDts},
      {"A_TRUEHD", Codec::kTrueHd},
      {"A_MPEG/L2", Codec::kMp2},
      {"A_ALAC", Codec::kAlac},
      {"A_PCM/", Codec::kPcm},
      {"A_WAVPACK4", Codec::kWavPack},
  };
  for (const auto &each : kNamed) {
    if (each.id.ends_with('/') ? id.starts_with(each.id) : id == each.id) {
      return each.codec;
    }
  }
  return Codec::kUnknown;
}

// A track's codec and what configures it, from its identifier and private data, which for tracks
// carried as Video for Windows and the Audio Compression Manager carried them is a
// BITMAPINFOHEADER or WAVEFORMATEX (riff.h).
void describe(std::string_view id, std::span<const uint8_t> specific, Track &about) {
  if (id == "V_MS/VFW/FOURCC") {
    Track header;
    if (fromBitmapInfo(specific, header)) {
      about.codec = header.codec;
      about.tag = header.tag;
      about.bits = header.bits;
      about.config = std::move(header.config);
    }
    return;
  }
  if (id == "A_MS/ACM") {
    Track header;
    if (fromWaveFormat(specific, header)) {
      about.codec = header.codec;
      about.tag = header.tag;
      about.bits = header.bits;
      about.floating = header.floating;
      about.blockAlign = header.blockAlign;
      about.bitRate = header.bitRate;
      about.config = std::move(header.config);
    }
    return;
  }
  about.codec = codecOf(id);
  about.config.assign(specific.begin(), specific.end());
  if (about.codec == Codec::kPcm) {
    about.bigEndian = id == "A_PCM/INT/BIG";
    about.floating = id == "A_PCM/FLOAT/IEEE";
  }
  // A ProRes track's private data is the FourCC naming its kind.
  if (about.codec == Codec::kProRes && specific.size() == 4) {
    about.tag = fourcc(std::string_view(reinterpret_cast<const char *>(specific.data()), 4));
  }
}

// How many cues before the last one at or before a time a seek looks back through, for a track the
// cues do not name, before it reads the clusters from the start instead.
constexpr int kCuesBack = 8;

class Matroska;

// A cursor's place: the cluster, the block in it, and the frame of a laced block.
class MatroskaCursor : public Cursor {
public:
  MatroskaCursor(Matroska &container, const mkvparser::Track *track)
      : container_(container), track_(track) {}

  bool next(Packet &packet) override;
  Time seek(Time time) override;

private:
  // The next block of this track after the place, from the first cluster's start when there is
  // none.
  bool advance();

  Matroska &container_;
  const mkvparser::Track *track_;
  const mkvparser::Cluster *cluster_ = nullptr;
  const mkvparser::BlockEntry *entry_ = nullptr;
  int frame_ = 0;
  bool started_ = false;
};

// A block and the cluster holding it.
struct Placed {
  const mkvparser::Cluster *cluster = nullptr;
  const mkvparser::BlockEntry *entry = nullptr;
};

class Matroska : public Container {
public:
  explicit Matroska(std::shared_ptr<Source> source) : reader_(std::move(source)) {}
  ~Matroska() override { delete segment_; }
  Matroska(const Matroska &) = delete;
  Matroska &operator=(const Matroska &) = delete;

  bool parse() {
    long long position = 0;
    mkvparser::EBMLHeader header;
    if (header.Parse(&reader_, position) < 0) {
      return false;
    }
    std::string_view type = header.m_docType ? header.m_docType : "";
    format = type == "webm" ? "WebM" : "Matroska";
    if (mkvparser::Segment::CreateInstance(&reader_, position, segment_) != 0 || !segment_ ||
        segment_->ParseHeaders() != 0) {
      return false;
    }
    findCues();
    loadCluster();

    const auto *information = segment_->GetInfo();
    auto nanoseconds = information ? information->GetDuration() : -1;
    duration = nanoseconds > 0 ? static_cast<Time>(nanoseconds / 1000) : lastTime();
    const auto *listed = segment_->GetTracks();
    if (!listed) {
      return false;
    }
    for (unsigned long index = 0; index < listed->GetTracksCount(); ++index) {
      const auto *track = listed->GetTrackByIndex(index);
      if (!track || (track->GetType() != mkvparser::Track::kVideo &&
                     track->GetType() != mkvparser::Track::kAudio)) {
        continue;
      }
      Track about;
      size_t size = 0;
      const auto *specific = track->GetCodecPrivate(size);
      describe(track->GetCodecId() ? track->GetCodecId() : "",
               specific ? std::span<const uint8_t>(specific, size) : std::span<const uint8_t>(),
               about);
      about.duration = duration;
      if (track->GetType() == mkvparser::Track::kVideo) {
        const auto *video = static_cast<const mkvparser::VideoTrack *>(track);
        about.video = true;
        about.width = static_cast<uint32_t>(std::max<long long>(video->GetWidth(), 0));
        about.height = static_cast<uint32_t>(std::max<long long>(video->GetHeight(), 0));
        if (const auto *colour = video->GetColour()) {
          auto said = [](long long value) {
            return value >= 0 && value < 256 ? static_cast<uint8_t>(value) : Color::kUnsaid;
          };
          // Matroska's range 2 is the full one.
          about.color = {said(colour->primaries), said(colour->transfer_characteristics),
                         said(colour->matrix_coefficients), colour->range == 2};
          // Neither is there where the file does not say, as its numbers are the largest there are.
          const auto *mastering = colour->mastering_metadata;
          about.color.peak = Color::peakOf(static_cast<double>(colour->max_cll),
                                           mastering ? mastering->luminance_max : 0);
        }
      } else {
        const auto *audio = static_cast<const mkvparser::AudioTrack *>(track);
        about.rate = static_cast<uint32_t>(std::max(audio->GetSamplingRate(), 0.0));
        about.channels = static_cast<uint32_t>(std::max<long long>(audio->GetChannels(), 0));
        if (about.bits == 0) {
          about.bits = static_cast<uint16_t>(std::clamp<long long>(audio->GetBitDepth(), 0, 64));
        }
        // The samples the codec says come before the presentation, which Opus's pre-skip says too.
        about.delay = track->GetCodecDelay() * about.rate / 1000000000ull;
      }
      tracks.push_back(std::move(about));
      tracked_.push_back(track);
    }
    return !tracks.empty();
  }

  std::unique_ptr<Cursor> cursor(size_t track) override {
    if (track >= tracked_.size()) {
      return nullptr;
    }
    return std::make_unique<MatroskaCursor>(*this, tracked_[track]);
  }

  // The first cluster, or the end of the stream when there is none.
  const mkvparser::Cluster *first() {
    if (segment_->GetCount() == 0) {
      loadCluster();
    }
    return segment_->GetFirst();
  }

  // The cluster after `cluster`, its place read when cursors have read no further: the end of the
  // stream, or null, after the last.
  const mkvparser::Cluster *after(const mkvparser::Cluster *cluster) {
    for (;;) {
      const auto *next = segment_->GetNext(cluster);
      if (!next || !next->EOS() || !loadCluster()) {
        return next;
      }
    }
  }

  // Where reading `track` from `nanoseconds` begins: the last of its key blocks at or before the
  // time, or nothing when it has none before it. A cue for the track names one. A track no cue
  // names, as a film's sound seldom is, is looked for from the cluster the last cue at or before
  // the time names, for any track, and from a few cues back where it has no key block between that
  // and the time. A file without cues is read from its first cluster as far as the time.
  Placed keyBefore(const mkvparser::Track *track, long long nanoseconds) {
    Placed found;
    if (cued()) {
      auto last = std::upper_bound(points_.begin(), points_.end(), nanoseconds,
                                   [&](long long time, const mkvparser::CuePoint *point) {
                                     return time < point->GetTime(segment_);
                                   });
      for (auto at = last; at != points_.begin();) {
        const auto *point = *--at;
        if (const auto *position = point->Find(track)) {
          if (const auto *entry = segment_->GetCues()->GetBlock(point, position)) {
            return {entry->GetCluster(), entry};
          }
          break;
        }
      }
      auto back = 0;
      for (auto at = last; at != points_.begin() && back < kCuesBack; ++back) {
        const auto *cluster = clusterOf(*--at);
        if (cluster && fromCluster(cluster, track, nanoseconds, found)) {
          return found;
        }
      }
    }

    // The clusters beginning no later than the time, and the last of them holding a key block of
    // the track before it.
    std::vector<const mkvparser::Cluster *> passed;
    for (const auto *cluster = first(); cluster && !cluster->EOS(); cluster = after(cluster)) {
      auto time = cluster->GetTime();
      if (time < 0 || (time > nanoseconds && !passed.empty())) {
        break;
      }
      passed.push_back(cluster);
    }
    for (auto at = passed.rbegin(); at != passed.rend() && !found.entry; ++at) {
      within(*at, track, nanoseconds, found);
    }
    return found;
  }

  std::mutex lock;
  Reader &reader() { return reader_; }

private:
  // The cues, wherever the seek head says they are, as it says they follow the clusters in most
  // files; read whole, as they lie together and are small beside the clusters.
  void findCues() {
    if (!segment_->GetCues()) {
      const auto *head = segment_->GetSeekHead();
      for (int index = 0; head && index < head->GetCount(); ++index) {
        const auto *entry = head->GetEntry(index);
        if (entry && entry->id == libwebm::kMkvCues) {
          long long position = 0;
          long length = 0;
          segment_->ParseCues(entry->pos, position, length);
          break;
        }
      }
    }
    const auto *cues = segment_->GetCues();
    if (!cues) {
      return;
    }
    while (!cues->DoneParsing() && cues->LoadCuePoint()) {
    }
    for (const auto *point = cues->GetFirst(); point; point = cues->GetNext(point)) {
      points_.push_back(point);
    }
  }

  // Whether a seek can go to the clusters cues name. The parser finds the cluster after one it was
  // sent to only within a segment that says how long it is.
  bool cued() const { return !points_.empty() && segment_->m_size >= 0; }

  // The cluster a cue names for any track.
  const mkvparser::Cluster *clusterOf(const mkvparser::CuePoint *point) {
    const auto *listed = segment_->GetTracks();
    for (unsigned long index = 0; index < listed->GetTracksCount(); ++index) {
      const auto *track = listed->GetTrackByIndex(index);
      if (const auto *position = track ? point->Find(track) : nullptr) {
        return segment_->FindOrPreloadCluster(position->m_pos);
      }
    }
    return nullptr;
  }

  // The last key block of `track` at or before `nanoseconds` in `cluster`, into `found`; true once
  // a block past the time is reached.
  static bool within(const mkvparser::Cluster *cluster, const mkvparser::Track *track,
                     long long nanoseconds, Placed &found) {
    const mkvparser::BlockEntry *entry = nullptr;
    if (cluster->GetFirst(entry) < 0) {
      return true;
    }
    while (entry && !entry->EOS()) {
      const auto *block = entry->GetBlock();
      if (block->GetTime(cluster) > nanoseconds) {
        return true;
      }
      if (block->GetTrackNumber() == track->GetNumber() && block->IsKey()) {
        found = {cluster, entry};
      }
      if (cluster->GetNext(entry, entry) < 0) {
        return true;
      }
    }
    return false;
  }

  // The last key block of `track` at or before `nanoseconds`, from `cluster` on; whether there is
  // one there.
  bool fromCluster(const mkvparser::Cluster *cluster, const mkvparser::Track *track,
                   long long nanoseconds, Placed &found) {
    for (; cluster && !cluster->EOS(); cluster = after(cluster)) {
      if (within(cluster, track, nanoseconds, found)) {
        break;
      }
    }
    return found.entry != nullptr;
  }

  // Reads the place of the cluster after the last one read; whether there was one.
  bool loadCluster() {
    auto before = segment_->GetCount();
    long long position = 0;
    long length = 0;
    return segment_->LoadCluster(position, length) == 0 && segment_->GetCount() > before;
  }

  // When the last block is, for a file that does not say how long it lasts: read on from the
  // cluster the last cue names, or from the first cluster in a file without cues, to the last.
  Time lastTime() {
    const mkvparser::Cluster *cluster = cued() ? clusterOf(points_.back()) : nullptr;
    if (!cluster) {
      cluster = first();
    }
    const mkvparser::Cluster *last = nullptr;
    for (; cluster && !cluster->EOS(); cluster = after(cluster)) {
      last = cluster;
    }
    Time time = 0;
    const mkvparser::BlockEntry *entry = nullptr;
    if (!last || last->GetFirst(entry) < 0) {
      return time;
    }
    while (entry && !entry->EOS()) {
      time = std::max<Time>(time, entry->GetBlock()->GetTime(last) / 1000);
      if (last->GetNext(entry, entry) < 0) {
        break;
      }
    }
    return time;
  }

  Reader reader_;
  mkvparser::Segment *segment_ = nullptr;
  std::vector<const mkvparser::Track *> tracked_;
  // The cue points, in the order of their times.
  std::vector<const mkvparser::CuePoint *> points_;
};

bool MatroskaCursor::advance() {
  for (;;) {
    if (!started_) {
      started_ = true;
      cluster_ = container_.first();
      entry_ = nullptr;
      if (!cluster_ || cluster_->EOS() || cluster_->GetFirst(entry_) < 0) {
        return false;
      }
    } else if (!entry_ || entry_->EOS() || cluster_->GetNext(entry_, entry_) < 0) {
      return false;
    }
    while (!entry_ || entry_->EOS()) {
      cluster_ = container_.after(cluster_);
      if (!cluster_ || cluster_->EOS() || cluster_->GetFirst(entry_) < 0) {
        return false;
      }
    }
    if (entry_->GetBlock()->GetTrackNumber() == track_->GetNumber()) {
      frame_ = 0;
      return true;
    }
  }
}

bool MatroskaCursor::next(Packet &packet) {
  std::lock_guard guard(container_.lock);
  if (!entry_ || entry_->EOS() || frame_ >= entry_->GetBlock()->GetFrameCount()) {
    if (!advance()) {
      return false;
    }
  }
  const auto *block = entry_->GetBlock();
  const auto &frame = block->GetFrame(frame_++);
  if (frame.len <= 0) {
    return false;
  }
  packet.data.resize(static_cast<size_t>(frame.len));
  if (frame.Read(&container_.reader(), packet.data.data()) < 0) {
    return false;
  }
  packet.pts = static_cast<Time>(block->GetTime(cluster_) / 1000);
  packet.duration = 0;
  packet.key = block->IsKey();
  return true;
}

Time MatroskaCursor::seek(Time time) {
  std::lock_guard guard(container_.lock);
  auto found = container_.keyBefore(track_, static_cast<long long>(std::max<Time>(time, 0)) * 1000);
  frame_ = 0;
  if (!found.entry || !found.cluster) {
    // Nothing to begin with before the time: from the start.
    started_ = false;
    entry_ = nullptr;
    return 0;
  }
  // next() reads this block's frames first.
  started_ = true;
  cluster_ = found.cluster;
  entry_ = found.entry;
  return static_cast<Time>(found.entry->GetBlock()->GetTime(found.cluster) / 1000);
}
} // namespace

bool isMatroska(std::span<const uint8_t> head) {
  return head.size() >= 4 && head[0] == 0x1a && head[1] == 0x45 && head[2] == 0xdf &&
         head[3] == 0xa3;
}

std::unique_ptr<Container> openMatroska(std::shared_ptr<Source> source) {
  auto container = std::make_unique<Matroska>(std::move(source));
  if (!container->parse()) {
    return nullptr;
  }
  return container;
}
} // namespace desktop::media
