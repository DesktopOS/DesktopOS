#include "reader.h"
#include <algorithm>
#include <cstring>
#include <mkvparser/mkvparser.h>
#include <mutex>
#include <string_view>

// Matroska and WebM files, read with libwebm's mkvparser through a reader of the engine's own.
// Every cluster's place is read as the file opens; a cluster's blocks are parsed as a cursor
// reaches them, under one lock, since the parser keeps what it has parsed in the segment the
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
  return Codec::kUnknown;
}

class Matroska;

// A cursor's place: the cluster, the block in it, and the frame of a laced block.
class MatroskaCursor : public Cursor {
public:
  MatroskaCursor(Matroska &container, const mkvparser::Track *track)
      : container_(container), track_(track) {}

  bool next(Packet &packet) override;
  Time seek(Time time) override;

private:
  // The next block of this track after the place, from the cluster's start when there is none.
  bool advance();

  Matroska &container_;
  const mkvparser::Track *track_;
  const mkvparser::Cluster *cluster_ = nullptr;
  const mkvparser::BlockEntry *entry_ = nullptr;
  int frame_ = 0;
  bool started_ = false;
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
        segment_->Load() < 0) {
      return false;
    }
    const auto *cues = segment_->GetCues();
    while (cues && !cues->DoneParsing()) {
      cues->LoadCuePoint();
    }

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
      about.codec = codecOf(track->GetCodecId() ? track->GetCodecId() : "");
      size_t size = 0;
      const auto *specific = track->GetCodecPrivate(size);
      if (specific && size) {
        about.config.assign(specific, specific + size);
      }
      about.duration = duration;
      if (track->GetType() == mkvparser::Track::kVideo) {
        const auto *video = static_cast<const mkvparser::VideoTrack *>(track);
        about.video = true;
        about.width = static_cast<uint32_t>(std::max<long long>(video->GetWidth(), 0));
        about.height = static_cast<uint32_t>(std::max<long long>(video->GetHeight(), 0));
        if (const auto *colour = video->GetColour()) {
          if (colour->matrix_coefficients >= 0 && colour->matrix_coefficients < 256) {
            about.matrix = static_cast<uint8_t>(colour->matrix_coefficients);
          }
          // Matroska's 2 is the full range.
          about.fullRange = colour->range == 2;
        }
      } else {
        const auto *audio = static_cast<const mkvparser::AudioTrack *>(track);
        about.rate = static_cast<uint32_t>(std::max(audio->GetSamplingRate(), 0.0));
        about.channels = static_cast<uint32_t>(std::max<long long>(audio->GetChannels(), 0));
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

  std::mutex lock;
  mkvparser::Segment *segment() { return segment_; }
  Reader &reader() { return reader_; }

private:
  // When the last cluster's last block is, for a file that does not say how long it lasts.
  Time lastTime() {
    Time last = 0;
    const auto *cluster = segment_->GetLast();
    const mkvparser::BlockEntry *entry = nullptr;
    if (!cluster || cluster->EOS() || cluster->GetFirst(entry) < 0) {
      return last;
    }
    while (entry && !entry->EOS()) {
      last = std::max<Time>(last, entry->GetBlock()->GetTime(cluster) / 1000);
      if (cluster->GetNext(entry, entry) < 0) {
        break;
      }
    }
    return last;
  }

  Reader reader_;
  mkvparser::Segment *segment_ = nullptr;
  std::vector<const mkvparser::Track *> tracked_;
};

bool MatroskaCursor::advance() {
  auto *segment = container_.segment();
  for (;;) {
    if (!started_) {
      started_ = true;
      cluster_ = segment->GetFirst();
      entry_ = nullptr;
      if (!cluster_ || cluster_->EOS() || cluster_->GetFirst(entry_) < 0) {
        return false;
      }
    } else if (!entry_ || entry_->EOS() || cluster_->GetNext(entry_, entry_) < 0) {
      return false;
    }
    while (!entry_ || entry_->EOS()) {
      cluster_ = segment->GetNext(cluster_);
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
  auto *segment = container_.segment();
  auto nanoseconds = static_cast<long long>(std::max<Time>(time, 0)) * 1000;
  const mkvparser::Cluster *chosenCluster = nullptr;
  const mkvparser::BlockEntry *chosen = nullptr;
  // A cue for the track at or before the time names a key block, where the file has cues.
  if (const auto *cues = segment->GetCues()) {
    const mkvparser::CuePoint *point = nullptr;
    const mkvparser::CuePoint::TrackPosition *position = nullptr;
    if (cues->Find(nanoseconds, track_, point, position) && point && position) {
      chosen = cues->GetBlock(point, position);
      chosenCluster = chosen ? chosen->GetCluster() : nullptr;
    }
  }
  // Otherwise the last key block of the track at or before the time, from the start.
  if (!chosen) {
    for (const auto *cluster = segment->GetFirst(); cluster && !cluster->EOS();
         cluster = segment->GetNext(cluster)) {
      const mkvparser::BlockEntry *entry = nullptr;
      if (cluster->GetFirst(entry) < 0) {
        break;
      }
      auto past = false;
      while (entry && !entry->EOS()) {
        const auto *block = entry->GetBlock();
        if (block->GetTime(cluster) > nanoseconds) {
          past = true;
          break;
        }
        if (block->GetTrackNumber() == track_->GetNumber() && block->IsKey()) {
          chosen = entry;
          chosenCluster = cluster;
        }
        if (cluster->GetNext(entry, entry) < 0) {
          break;
        }
      }
      if (past) {
        break;
      }
    }
  }
  frame_ = 0;
  if (!chosen || !chosenCluster) {
    // Nothing to begin with before the time: from the start.
    started_ = false;
    entry_ = nullptr;
    return 0;
  }
  // next() reads this block's frames first.
  started_ = true;
  cluster_ = chosenCluster;
  entry_ = chosen;
  return static_cast<Time>(chosen->GetBlock()->GetTime(chosenCluster) / 1000);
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
