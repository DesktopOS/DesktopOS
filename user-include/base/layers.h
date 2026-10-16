/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   System and user layers
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <array>
#include <string_view>

// The two trees that installed things are found in: the user volume at /User, and the sealed system
// volume at /Desktop. A category present in both, such as Fonts, is searched in each, and what the
// user volume holds wins. See services/storage.md and services/user-volume-proposal.md.
//
// Header only and free of the executor, so libraries that use nothing above libc can follow it.
namespace desktop::base {

enum class Layer { kUser, kSystem };

struct LayerRoot {
  Layer layer;
  std::string_view path;
};

// The roots in search order, user first. /User is absent before the user volume attaches, after it
// is removed, and with user=none; a search then finds nothing there and moves on.
inline constexpr std::array<LayerRoot, 2> kLayers = {{
    {Layer::kUser, "/User"},
    {Layer::kSystem, "/Desktop"},
}};
} // namespace desktop::base
