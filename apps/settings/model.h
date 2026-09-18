#pragma once
#include <array>
#include <ui/controls.h>

namespace desktop::settings {
class Model {
public:
  ui::State<std::string> name{"My Desktop"};
  ui::State<bool> notifications{true};
  ui::State<bool> reducedMotion{false};
  ui::Lifetime lifetime;
  bool busy = false;
  std::string status = "Preview preferences; changes stay in this window.";
  std::function<void()> save;

  ui::Element view() {
    using namespace ui;
    std::vector<Element> list;
    for (size_t i = 0; i < features_.size(); ++i) {
      list.push_back(checkbox("feature-" + std::to_string(i), names_[i], features_[i].bind()));
    }
    return scroll(
        "settings",
        {label("title", "Settings"), label("intro", "Desktop preferences preview"),
         field("name", "Desktop name", name.bind()),
         checkbox("notifications", "Show notifications", notifications.bind()),
         checkbox("motion", "Reduce motion", reducedMotion.bind()),
         label("features", "Quick access items"), scroll("list", std::move(list), 160),
         button("save", busy ? "Applying..." : "Apply",
                {lifetime.token(),
                 [this] {
                   if (save) {
                     save();
                   }
                 }},
                !busy && !name.get().empty()),
         button("reset", "Restore defaults", {lifetime.token(), [this] { reset(); }}, !busy),
         label("status", status),
         label("help", "Tab / Shift+Tab: focus. Space: toggle. Arrows: edit or scroll.")});
  }
  void reset() {
    name.set("My Desktop");
    notifications.set(true);
    reducedMotion.set(false);
    for (size_t i = 0; i < features_.size(); ++i) {
      features_[i].set(i < 3);
    }
    status = "Preview defaults restored.";
  }

  void setFeature(size_t index, bool enabled) {
    if (index < features_.size()) {
      features_[index].set(enabled);
    }
  }

  bool feature(size_t index) const { return index < features_.size() && features_[index].get(); }

private:
  const std::array<const char *, 8> names_{"Files",        "Console",           "Settings",
                                           "Drawing demo", "Processes",         "Storage",
                                           "Devices",      "System information"};
  std::array<ui::State<bool>, 8> features_{ui::State<bool>(true),  ui::State<bool>(true),
                                           ui::State<bool>(true),  ui::State<bool>(false),
                                           ui::State<bool>(false), ui::State<bool>(false),
                                           ui::State<bool>(false), ui::State<bool>(false)};
};
} // namespace desktop::settings
