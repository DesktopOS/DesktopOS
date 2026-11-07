#include <base/log.h>
#include <ui/fonts.h>

namespace desktop::ui {
namespace {
bool installed(const std::string &family) {
  return drawing::installedFonts()->matchFamily(family.c_str())->count() > 0;
}
} // namespace

std::string installedFamily(const Font &font, const Font &fallback) {
  if (installed(font.family) || font.family == fallback.family) {
    return font.family;
  }
  base::logWarning("Using %s in place of %s, which is not installed.", fallback.family.c_str(),
                   font.family.c_str());
  return fallback.family;
}

bool Fonts::open(const Appearance &appearance) {
  faces_.reset();
  size_ = appearance.ui.size;
  family_ = installedFamily(appearance.ui, Appearance{}.ui);
  monospace_ = appearance.monospace;
  monospace_.family = installedFamily(appearance.monospace, Appearance{}.monospace);
  return installed(family_);
}

void Fonts::restyle(const Appearance &appearance) {
  faces_.reset();
  size_ = appearance.ui.size;
  // A fixed-width family that is not installed keeps the one in use.
  monospace_.size = appearance.monospace.size;
  monospace_.bold = appearance.monospace.bold;
  if (installed(appearance.monospace.family)) {
    monospace_.family = appearance.monospace.family;
  }
  if (appearance.ui.family == family_) {
    return;
  }
  if (!installed(appearance.ui.family)) {
    base::logError("The font family %s is not installed; keeping %s.", appearance.ui.family.c_str(),
                   family_.c_str());
    return;
  }
  family_ = appearance.ui.family;
}

Faces *Fonts::at(uint32_t scale) {
  if (faces_ && faces_->scale() == scale) {
    return faces_.get();
  }
  faces_ =
      Faces::open(family_, size_, scale, true, monospace_.family.empty() ? nullptr : &monospace_);
  ++generation_;
  return faces_.get();
}
} // namespace desktop::ui
