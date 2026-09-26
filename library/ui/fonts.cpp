#include <base/log.h>
#include <ui/fonts.h>

// Kept apart from faces.cpp because opening an installed font needs /Desktop/Fonts, which the host
// test build does not have.
namespace desktop::ui {
namespace {
std::string boldFile(const Appearance &appearance) {
  return Font{appearance.ui.family, appearance.ui.size, true}.file();
}
} // namespace

bool Fonts::open(const Appearance &appearance) {
  faces_.reset();
  size_ = appearance.ui.size;
  file_ = appearance.ui.file();
  text_ = font::Font::open(file_);
  figures_ = font::Font::open(boldFile(appearance));
  if (text_ && !figures_) {
    base::logError("Could not open the font %s; the battery will show no percentage.",
                   boldFile(appearance).c_str());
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
  figures_ = font::Font::open(boldFile(appearance));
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
  return faces_.get();
}
} // namespace desktop::ui
