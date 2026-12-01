#include <algorithm>
#include <base/log.h>
#include <drawing/text.h>
#include <ui/fonts.h>
#include <utility>
#include <window/geometry.h>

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
  faces_.clear();
  current_ = nullptr;
  size_ = appearance.ui.size;
  family_ = installedFamily(appearance.ui, Appearance{}.ui);
  monospace_ = appearance.monospace;
  monospace_.family = installedFamily(appearance.monospace, Appearance{}.monospace);
  return installed(family_);
}

void Fonts::restyle(const Appearance &appearance) {
  faces_.clear();
  current_ = nullptr;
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

std::vector<std::string> installedFamilies(bool fixedPitch) {
  static const auto lists = [] {
    std::pair<std::vector<std::string>, std::vector<std::string>> found;
    auto fonts = drawing::installedFonts();
    for (int index = 0; index < fonts->countFamilies(); ++index) {
      SkString family;
      fonts->getFamilyName(index, &family);
      found.first.emplace_back(family.c_str());
      sk_sp<SkFontStyleSet> styles = fonts->createStyleSet(index);
      if (auto face = styles ? styles->createTypeface(0) : nullptr; face && face->isFixedPitch()) {
        found.second.emplace_back(family.c_str());
      }
    }
    std::sort(found.first.begin(), found.first.end());
    std::sort(found.second.begin(), found.second.end());
    return found;
  }();
  return fixedPitch ? lists.second : lists.first;
}

float Fonts::growth() {
  auto *faces = current_ ? current_ : at(window::kUnitScale);
  return faces ? faces->growth() : 0;
}

Faces *Fonts::at(uint32_t scale) {
  for (const auto &faces : faces_) {
    if (faces->scale() == scale) {
      return current_ = faces.get();
    }
  }
  auto faces =
      Faces::open(family_, size_, scale, true, monospace_.family.empty() ? nullptr : &monospace_);
  if (!faces) {
    return current_ = nullptr;
  }
  ++generation_;
  faces_.push_back(std::move(faces));
  return current_ = faces_.back().get();
}
} // namespace desktop::ui
