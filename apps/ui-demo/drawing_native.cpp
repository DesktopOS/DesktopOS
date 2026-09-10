#include "scene.h"
#include <algorithm>

namespace desktop::demo {
namespace {
class NativePainter final : public ScenePainter {
public:
  NativePainter(const font::Target &target, font::Face &title, font::Face &body)
      : target_(target), title_(title), body_(body) {}
  void rectangle(window::Rectangle area, uint32_t color) override {
    area = area.meet({0, 0, target_.width, target_.height});
    for (uint32_t y = area.y; y < area.bottom(); ++y) {
      auto *row = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(target_.pixels) +
                                               size_t(y) * target_.stride);
      std::fill(row + area.x, row + area.right(), color);
    }
  }
  void text(bool title, std::string_view value, int32_t x, int32_t baseline, uint32_t color,
            window::Rectangle clip) override {
    font::draw(target_, title ? title_ : body_, value, x, baseline, color, clip);
  }

private:
  font::Target target_;
  font::Face &title_;
  font::Face &body_;
};
} // namespace
window::Rectangle paint(const font::Target &target, const Drawing &drawing, font::Face &title,
                        font::Face &body) {
  NativePainter painter(target, title, body);
  return paintScene(painter, drawing, target.width, target.height);
}
} // namespace desktop::demo
