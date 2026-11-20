// Chromium's decryption configuration of a buffer. The system decodes no protected content, so no
// buffer carries one, but the decoders name it.
#pragma once
#include <media/base/encryption_pattern.h>
#include <media/base/encryption_scheme.h>
#include <media/base/subsample_entry.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace media {
class DecryptConfig {
public:
  static constexpr size_t kDecryptionKeySize = 16;

  DecryptConfig(EncryptionScheme scheme, std::string key_id, std::string iv,
                std::vector<SubsampleEntry> subsamples,
                std::optional<EncryptionPattern> pattern = std::nullopt)
      : scheme_(scheme), key_id_(std::move(key_id)), iv_(std::move(iv)),
        subsamples_(std::move(subsamples)), pattern_(pattern) {}
  static std::unique_ptr<DecryptConfig> CreateCencConfig(std::string key_id, std::string iv,
                                                         std::vector<SubsampleEntry> subsamples) {
    return std::make_unique<DecryptConfig>(EncryptionScheme::kCenc, std::move(key_id),
                                           std::move(iv), std::move(subsamples));
  }
  static std::unique_ptr<DecryptConfig> CreateCbcsConfig(std::string key_id, std::string iv,
                                                         std::vector<SubsampleEntry> subsamples,
                                                         std::optional<EncryptionPattern> pattern) {
    return std::make_unique<DecryptConfig>(EncryptionScheme::kCbcs, std::move(key_id),
                                           std::move(iv), std::move(subsamples), pattern);
  }

  const std::string &key_id() const { return key_id_; }
  const std::string &iv() const { return iv_; }
  const std::vector<SubsampleEntry> &subsamples() const { return subsamples_; }
  EncryptionScheme encryption_scheme() const { return scheme_; }
  const std::optional<EncryptionPattern> &encryption_pattern() const { return pattern_; }
  std::unique_ptr<DecryptConfig> Clone() const { return std::make_unique<DecryptConfig>(*this); }
  std::unique_ptr<DecryptConfig> CopyNewSubsamplesIV(const std::vector<SubsampleEntry> &subsamples,
                                                     const std::string &iv) const {
    auto copy = Clone();
    copy->subsamples_ = subsamples;
    copy->iv_ = iv;
    return copy;
  }
  bool HasPattern() const { return pattern_.has_value(); }
  bool Matches(const DecryptConfig &other) const {
    return scheme_ == other.scheme_ && key_id_ == other.key_id_ && iv_ == other.iv_ &&
           subsamples_ == other.subsamples_ && pattern_ == other.pattern_;
  }

private:
  EncryptionScheme scheme_;
  std::string key_id_, iv_;
  std::vector<SubsampleEntry> subsamples_;
  std::optional<EncryptionPattern> pattern_;
};
} // namespace media
