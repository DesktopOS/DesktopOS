/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What each swapchain image missed
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "scene.h"
#include <map>
#include <vector>

namespace desktop::compositor {

// What each image of a swapchain missed since it was last drawn, so a pass redraws only that and
// its own damage. Images are told apart by any pointer that stays the same for an image, such as
// its surface. Arithmetic over rectangles, so it is tested on the build machine.
class ImageAges {
public:
  // Before compositing onto `image`: records what `scene` has damaged, which every other image will
  // miss, and then damages in `scene` what `image` missed. An image never drawn is damaged whole.
  void begin(const void *image, Scene &scene) {
    current_ = image;
    changed_ = scene.damaged();

    const auto &output = scene.output();
    auto found = missed_.find(image);
    if (found == missed_.end()) {
      scene.damage(Rectangle{0, 0, output.width, output.height});
      return;
    }
    for (const auto &rectangle : found->second) {
      scene.damage(rectangle);
    }
    found->second.clear();
  }

  // Once `image` has been drawn and presented: every other image missed what changed. Only that,
  // since an image that also inherited another's catch-up would pass a whole-screen redraw back and
  // forth for good.
  void finish() {
    for (auto &[image, missed] : missed_) {
      if (image == current_) {
        continue;
      }
      missed.insert(missed.end(), changed_.begin(), changed_.end());

      // As the Scene bounds its own damage: past this many, one rectangle holding them all.
      if (missed.size() > Scene::kMaximumDamage) {
        auto all = missed.front();
        for (const auto &rectangle : missed) {
          all = all.join(rectangle);
        }
        missed.assign(1, all);
      }
    }
    missed_.try_emplace(current_);
    current_ = nullptr;
    changed_.clear();
  }

  // Forgets every image, as when the swapchain goes.
  void clear() {
    missed_.clear();
    current_ = nullptr;
    changed_.clear();
  }

private:
  std::map<const void *, std::vector<Rectangle>> missed_;
  const void *current_ = nullptr;
  std::vector<Rectangle> changed_;
};
} // namespace desktop::compositor
