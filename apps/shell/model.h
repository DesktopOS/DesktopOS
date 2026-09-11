#pragma once
#include <ui/controls.h>

namespace desktop::shell {
class Model {
public:
  ui::State<std::string> name{""};
  ui::Lifetime lifetime;
  std::function<void(std::string)> launch;

  void submit() {
    if (name.get().empty() || !launch) {
      return;
    }
    auto submitted = name.get();
    name.set("");
    launch(std::move(submitted));
  }
  ui::Element view() {
    auto button = ui::button("launch", "Launch", {lifetime.token(), [this] { submit(); }},
                             !name.get().empty());
    button.width = 80;
    return ui::row("launcher",
                   {ui::field("app", "App name", name.bind(), true), std::move(button)});
  }
};
} // namespace desktop::shell
