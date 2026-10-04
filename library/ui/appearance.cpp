#include <settings/store.h>
#include <ui/appearance.h>

namespace desktop::ui {
namespace {
using settings::Store;
using settings::Value;

// `#RRGGBB` to 0x00RRGGBB. The schema's `color` format rejects anything else, so a value that fails
// here came from a store on some other schema, and the default stands.
void color(const Store &store, const std::string &key, uint32_t &into) {
  const Value *value = store.get("colors." + key);
  if (!value || !value->isString()) {
    return;
  }
  const auto &text = value->asString();
  if (text.size() != 7 || text[0] != '#') {
    return;
  }
  uint32_t parsed = 0;
  for (size_t i = 1; i < text.size(); ++i) {
    char c = text[i];
    uint32_t digit = c >= '0' && c <= '9'   ? c - '0'
                     : c >= 'a' && c <= 'f' ? c - 'a' + 10
                     : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                            : 16;
    if (digit == 16) {
      return;
    }
    parsed = parsed << 4 | digit;
  }
  into = parsed;
}

void font(const Store &store, const std::string &key, Font &into) {
  if (const Value *family = store.get("fonts." + key + ".family"); family && family->isString()) {
    into.family = family->asString();
  }
  if (const Value *size = store.get("fonts." + key + ".size");
      size && size->isInteger() && size->asInteger() > 0) {
    into.size = static_cast<uint32_t>(size->asInteger());
  }
  if (const Value *bold = store.get("fonts." + key + ".bold"); bold && bold->isBoolean()) {
    into.bold = bold->asBoolean();
  }
}
} // namespace

std::string Font::file() const {
  std::string name;
  for (char c : family) {
    if (c != ' ') {
      name += c;
    }
  }
  return name + (bold ? "-Bold" : "-Regular");
}

Appearance Appearance::from(const Store &store) {
  Appearance result;
  auto &c = result.colors;
  color(store, "face", c.face);
  color(store, "window", c.window);
  color(store, "text", c.text);
  color(store, "secondaryText", c.secondaryText);
  color(store, "grayText", c.grayText);
  color(store, "highlight", c.highlight);
  color(store, "shadow", c.shadow);
  color(store, "raiseShadow", c.raiseShadow);
  color(store, "darkShadow", c.darkShadow);
  color(store, "latched", c.latched);
  color(store, "pointedRule", c.pointedRule);
  color(store, "selection", c.selection);
  color(store, "selectionText", c.selectionText);
  color(store, "selectionRow", c.selectionRow);
  color(store, "inactiveSelectionRow", c.inactiveSelectionRow);
  color(store, "scrollThumb", c.scrollThumb);
  color(store, "scrollThumbPointed", c.scrollThumbPointed);
  color(store, "desktop", c.desktop);
  color(store, "caption.activeStart", c.caption.activeStart);
  color(store, "caption.activeEnd", c.caption.activeEnd);
  color(store, "caption.activeText", c.caption.activeText);
  color(store, "caption.inactiveStart", c.caption.inactiveStart);
  color(store, "caption.inactiveEnd", c.caption.inactiveEnd);
  color(store, "caption.inactiveText", c.caption.inactiveText);
  font(store, "ui", result.ui);
  font(store, "caption", result.caption);
  font(store, "monospace", result.monospace);
  return result;
}
} // namespace desktop::ui
