#include <base/log.h>
#include <ui/fonts.h>

// Kept apart from faces.cpp because opening an installed font needs /User/Fonts or /Desktop/Fonts,
// which the host test build does not have.
namespace desktop::ui {
namespace {
std::string boldFile(const Font &font) { return Font{font.family, font.size, true}.file(); }
} // namespace

std::unique_ptr<font::Font> openInstalled(const Font &font, const Font &fallback) {
  if (auto opened = font::Font::open(font.file())) {
    return opened;
  }
  if (fallback.file() == font.file()) {
    return nullptr;
  }
  base::logWarning("Using %s in place of %s.", fallback.file().c_str(), font.file().c_str());
  return font::Font::open(fallback.file());
}

bool Fonts::open(const Appearance &appearance) {
  faces_.reset();
  size_ = appearance.ui.size;

  // The family that opens, which is the default one when the appearance names a family that is not
  // installed, decides the headings and figures too. file_ stays the requested one, so a restyle to
  // the same appearance does not try again.
  const auto fallback = Appearance{}.ui;
  file_ = appearance.ui.file();
  text_ = font::Font::open(file_);
  auto family = appearance.ui;
  if (!text_ && (fallback.file() != file_)) {
    base::logWarning("Using %s in place of %s.", fallback.file().c_str(), file_.c_str());
    text_ = font::Font::open(fallback.file());
    family = fallback;
  }

  figures_ = font::Font::open(boldFile(family));
  if (text_ && !figures_) {
    base::logError("Could not open the font %s; headings use regular text and the battery shows no "
                   "percentage.",
                   boldFile(family).c_str());
  }
  return bool(text_);
}

void Fonts::restyle(const Appearance &appearance) {
  faces_.reset();
  size_ = appearance.ui.size;
  auto file = appearance.ui.file();
  if (file == file_) {
    return;
  }
  auto reopened = font::Font::open(file);
  if (!reopened) {
    base::logError("Could not open the font %s; keeping %s", file.c_str(), file_.c_str());
    return;
  }
  text_ = std::move(reopened);
  figures_ = font::Font::open(boldFile(appearance.ui));
  file_ = std::move(file);
}

Faces *Fonts::at(uint32_t scale) {
  if (faces_ && faces_->scale() == scale) {
    return faces_.get();
  }
  faces_.reset();
  if (!text_) {
    return nullptr;
  }
  faces_ = Faces::open(text_->bytes(), figures_ ? figures_->bytes() : font::Bytes{}, size_, scale);
  ++generation_;
  return faces_.get();
}
} // namespace desktop::ui
