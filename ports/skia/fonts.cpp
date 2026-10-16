/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installed fonts for Skia
 *   Desktop Skia Port
 **********************************************************/
// Compiled into libskia.so, since SkFontMgr_Custom and the FreeType typefaces it makes are private
// to Skia. The loader is adapted from Skia's SkFontMgr_custom_directory.cpp, which reads one
// directory; this reads several in order and lets the first hold a family and style. The manager
// adds what SkFontMgr_Custom lacks: every family name a font carries, and a font for a character
// the requested one has no glyph for.
#include "include/core/SkFontScanner.h"
#include "include/core/SkFontTypes.h"
#include "include/core/SkStream.h"
#include "src/core/SkOSFile.h"
#include "src/ports/SkFontMgr_custom.h"
#include "src/ports/SkTypeface_FreeType.h"
#include "src/utils/SkOSPath.h"
#include <map>
#include <skia/fonts.h>
#include <string>
#include <unicode/uchar.h>

namespace desktop::skia {
namespace {

bool sameStyle(const SkFontStyle &left, const SkFontStyle &right) {
  return left.weight() == right.weight() && left.width() == right.width() &&
         left.slant() == right.slant();
}

class Loader : public SkFontMgr_Custom::SystemFontLoader {
public:
  explicit Loader(const std::vector<std::string> &directories) : directories_(directories) {}

  void loadSystemFonts(const SkFontScanner *scanner,
                       SkFontMgr_Custom::Families *families) const override {
    for (const auto &directory : directories_) {
      // Families found before this directory, which hide its copies of their styles.
      auto earlier = families->size();
      for (const char *suffix : {".ttf", ".otf", ".ttc"}) {
        load(scanner, directory.c_str(), suffix, earlier, families);
      }
    }

    // SkFontMgr_Custom expects at least one family to fall back on.
    if (families->empty()) {
      auto *family = new SkFontStyleSet_Custom(SkString());
      families->push_back().reset(family);
      family->appendTypeface(sk_make_sp<SkTypeface_Empty>());
    }
  }

private:
  static SkFontStyleSet_Custom *find(SkFontMgr_Custom::Families &families, const SkString &name,
                                     int *index) {
    for (int at = 0; at < families.size(); ++at) {
      if (families[at]->getFamilyName().equals(name)) {
        *index = at;
        return families[at].get();
      }
    }
    return nullptr;
  }

  // Whether family `index`, if it was found in an earlier directory, already has `style`.
  static bool hidden(SkFontStyleSet_Custom *family, int index, int earlier,
                     const SkFontStyle &style) {
    if (index >= earlier) {
      return false;
    }
    for (int at = 0; at < family->count(); ++at) {
      SkFontStyle has;
      family->getStyle(at, &has, nullptr);
      if (sameStyle(has, style)) {
        return true;
      }
    }
    return false;
  }

  static void load(const SkFontScanner *scanner, const char *directory, const char *suffix,
                   int earlier, SkFontMgr_Custom::Families *families) {
    SkOSFile::Iter files(directory, suffix);
    SkString name;
    while (files.next(&name, false)) {
      SkString path(SkOSPath::Join(directory, name.c_str()));
      auto stream = SkStream::MakeFromFile(path.c_str());
      int faces = 0;
      if (!stream || !scanner->scanFile(stream.get(), &faces)) {
        continue;
      }

      for (int face = 0; face < faces; ++face) {
        int instances = 0;
        if (!scanner->scanFace(stream.get(), face, &instances)) {
          continue;
        }
        for (int instance = 0; instance <= instances; ++instance) {
          bool fixedPitch = false;
          SkString family;
          SkFontStyle style;
          if (!scanner->scanInstance(stream.get(), face, instance, &family, &style, &fixedPitch,
                                     nullptr, nullptr)) {
            continue;
          }

          int index = 0;
          auto *addTo = find(*families, family, &index);
          if (!addTo) {
            addTo = new SkFontStyleSet_Custom(family);
            index = families->size();
            families->push_back().reset(addTo);
          } else if (hidden(addTo, index, earlier, style)) {
            continue;
          }
          addTo->appendTypeface(sk_make_sp<SkTypeface_File>(style, fixedPitch, true, family,
                                                            path.c_str(), (instance << 16) + face));
        }
      }
    }
  }

  std::vector<std::string> directories_;
};
// Whether `typeface` draws in color: COLR layers or paint graphs, or embedded color bitmaps.
bool colored(const SkTypeface &typeface) {
  for (auto tag : {SkSetFourByteTag('C', 'O', 'L', 'R'), SkSetFourByteTag('C', 'B', 'D', 'T'),
                   SkSetFourByteTag('s', 'b', 'i', 'x')}) {
    if (typeface.getTableSize(tag)) {
      return true;
    }
  }
  return false;
}

// Whether the caller asked for emoji presentation, as SkParagraph does for an emoji sequence: the
// "Zsye" script subtag, in "und-Zsye" or any other language tag.
bool emojiPresentation(const char *bcp47[], int count) {
  for (int index = 0; index < count; ++index) {
    std::string_view tag(bcp47[index] ? bcp47[index] : "");
    if (tag.ends_with("Zsye") || tag.find("-Zsye-") != std::string_view::npos) {
      return true;
    }
  }
  return false;
}

class Manager : public SkFontMgr_Custom {
public:
  explicit Manager(const Loader &loader) : SkFontMgr_Custom(loader) {
    // A font names its family more than once: FreeType reports the legacy family (name ID 1), and a
    // font with more than four styles also carries a typographic one (16), which is what people and
    // settings use, "JetBrainsMono Nerd Font Mono" rather than "JetBrainsMono NFM". Each name is
    // kept for the first family that carries it.
    for (int index = 0; index < countFamilies(); ++index) {
      SkString primary;
      getFamilyName(index, &primary);
      auto set = createStyleSet(index);
      for (int style = 0; set && style < set->count(); ++style) {
        auto typeface = set->createTypeface(style);
        if (!typeface) {
          continue;
        }
        auto *names = typeface->createFamilyNameIterator();
        SkTypeface::LocalizedString name;
        while (names && names->next(&name)) {
          if (!name.fString.equals(primary)) {
            aliases_.emplace(name.fString.c_str(), index);
          }
        }
        if (names) {
          names->unref();
        }
      }
    }
  }

protected:
  sk_sp<SkFontStyleSet> onMatchFamily(const char family[]) const override {
    if (auto found = SkFontMgr_Custom::onMatchFamily(family)) {
      return found;
    }
    if (!family) {
      return nullptr;
    }
    auto alias = aliases_.find(family);
    return alias == aliases_.end() ? nullptr : createStyleSet(alias->second);
  }

  // The first family, in the order the directories were read, with a glyph for `character` in the
  // style nearest `style`; color fonts first for emoji presentation, which the caller asks for (as
  // SkParagraph does for an emoji sequence) or the character has by default (as HarfBuzz shaping
  // relies on). `family` is the one that lacked it, which the caller has already tried.
  sk_sp<SkTypeface> onMatchFamilyStyleCharacter(const char[], const SkFontStyle &style,
                                                const char *bcp47[], int bcp47Count,
                                                SkUnichar character) const override {
    auto emoji = emojiPresentation(bcp47, bcp47Count) ||
                 u_hasBinaryProperty(character, UCHAR_EMOJI_PRESENTATION);
    for (int pass = emoji ? 0 : 1; pass < 2; ++pass) {
      for (int index = 0; index < countFamilies(); ++index) {
        auto set = createStyleSet(index);
        auto typeface = set ? set->matchStyle(style) : nullptr;
        if (!typeface || (pass == 0 && !colored(*typeface))) {
          continue;
        }
        if (typeface->unicharToGlyph(character)) {
          return typeface;
        }
      }
    }
    return nullptr;
  }

private:
  std::map<std::string, int, std::less<>> aliases_;
};
} // namespace

sk_sp<SkFontMgr> makeFontManager(const std::vector<std::string> &directories) {
  return sk_make_sp<Manager>(Loader(directories));
}
} // namespace desktop::skia
