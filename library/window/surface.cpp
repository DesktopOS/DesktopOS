/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Window buffers drawn on the GPU
 *   Desktop Window Library
 **********************************************************/
#include <base/channel.h>
#include <base/files.h>
#include <base/rpc/client.h>
#include <exception>
#include <memory>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/geometry.h>
#include <window/surface.h>

#include "damage.h"

using namespace desktop;

// Blocking, so whichever thread calls waits for its own answer.
struct desktop_window_surface {
  explicit desktop_window_surface(base::Channel channel)
      : transport(std::move(channel), rpc::Window::kInterfaceId), window(transport) {}

  base::rpc::Client transport;
  rpc::Window::Client window;
};

namespace {
// A connection through Window.connect on `window`.
desktop_window_surface *connectThrough(rpc::Window::Client &window) {
  try {
    auto answer = window.connectRequest().send().wait();
    if (!answer.ok()) {
      return nullptr;
    }
    auto channel = answer.handles.window.take();
    return channel.valid() ? new desktop_window_surface(std::move(channel)) : nullptr;
  } catch (const std::exception &) {
    return nullptr;
  }
}
} // namespace

desktop_window_surface *desktop_window_surface_connect(uint64_t channel) {
  if (!channel) {
    return nullptr;
  }
  // The caller's channel, borrowed for one call and given back.
  base::rpc::Client transport(base::Channel(ChannelHandle(channel)), rpc::Window::kInterfaceId);
  rpc::Window::Client window(transport);
  auto *surface = connectThrough(window);
  (void)transport.take().release();
  return surface;
}

desktop_window_surface *desktop_window_surface_duplicate(desktop_window_surface *surface) {
  return surface ? connectThrough(surface->window) : nullptr;
}

void desktop_window_surface_close(desktop_window_surface *surface) { delete surface; }

int desktop_window_surface_configuration(desktop_window_surface *surface,
                                         desktop_window_configuration *configuration) {
  if (!surface || !configuration) {
    return -1;
  }
  try {
    // A generation the window never has, so the answer comes at once.
    auto request = surface->window.configureRequest();
    request.setSince(UINT32_MAX);
    auto answer = request.send().wait();
    if (!answer.ok()) {
      return -1;
    }
    auto results = answer.results();
    configuration->scale = results.getScale();
    configuration->width = window::pixelsFor(results.getWidth(), configuration->scale);
    configuration->height = window::pixelsFor(results.getHeight(), configuration->scale);
    configuration->generation = results.getGeneration();
    configuration->refresh_millihertz = results.getRefreshMillihertz();
    configuration->slowest_refresh_millihertz = results.getSlowestRefreshMillihertz();
    return 0;
  } catch (const std::exception &) {
    return -1;
  }
}

int desktop_window_surface_attach(desktop_window_surface *surface, int descriptor, uint32_t width,
                                  uint32_t height, uint32_t stride, uint32_t offset,
                                  uint64_t modifier, const desktop_window_plane *planes,
                                  uint32_t plane_count, uint32_t format, uint32_t *buffer) {
  const auto *files = base::fileOperations();
  if (!surface || !buffer || !files || !files->readHandle || (plane_count && !planes) ||
      (format > DESKTOP_WINDOW_FORMAT_XRGB2101010)) {
    return -1;
  }
  Handle held;
  HandleRights rights;
  if (files->readHandle(descriptor, &held, &rights)) {
    return -1;
  }
  try {
    auto request = surface->window.attachRequest();
    request.handles.resource = base::Channel(ChannelHandle(static_cast<uint64_t>(held)));
    request.setWidth(width);
    request.setHeight(height);
    request.setFormat(format == DESKTOP_WINDOW_FORMAT_ARGB8888      ? ::PixelFormat::ARGB8888
                      : format == DESKTOP_WINDOW_FORMAT_XRGB2101010 ? ::PixelFormat::XRGB2101010
                                                                    : ::PixelFormat::XRGB8888);
    request.setStride(stride);
    request.setOffset(offset);
    request.setModifier(modifier);
    auto list = request.initPlanes(plane_count);
    for (uint32_t index = 0; index < plane_count; ++index) {
      list[index].setOffset(planes[index].offset);
      list[index].setPitch(planes[index].pitch);
    }
    auto answer = request.send().wait();
    if (!answer.ok()) {
      return -1;
    }
    *buffer = answer.results().getBuffer();
    return 0;
  } catch (const std::exception &) {
    return -1;
  }
}

int desktop_window_surface_set_color(desktop_window_surface *surface, uint32_t primaries,
                                     uint32_t transfer, const float *parameters) {
  auto takesParameters = (transfer == DESKTOP_WINDOW_TRANSFER_PARAMETRIC) ||
                         (transfer == DESKTOP_WINDOW_TRANSFER_PQ) ||
                         (transfer == DESKTOP_WINDOW_TRANSFER_HLG) ||
                         (transfer == DESKTOP_WINDOW_TRANSFER_EXTENDED_SRGB);
  if (!surface || (takesParameters && !parameters)) {
    return -1;
  }
  try {
    auto request = surface->window.setColorRequest();
    auto described = request.initDescription().initDescribed();
    switch (primaries) {
    case DESKTOP_WINDOW_PRIMARIES_PREFERRED:
      described.getPrimaries().setPreferred();
      break;
    case DESKTOP_WINDOW_PRIMARIES_SRGB:
      described.getPrimaries().setNamed(::ColorPrimaries::SRGB);
      break;
    case DESKTOP_WINDOW_PRIMARIES_DISPLAY_P3:
      described.getPrimaries().setNamed(::ColorPrimaries::DISPLAY_P3);
      break;
    case DESKTOP_WINDOW_PRIMARIES_ADOBE_RGB:
      described.getPrimaries().setNamed(::ColorPrimaries::ADOBE_RGB);
      break;
    case DESKTOP_WINDOW_PRIMARIES_BT2020:
      described.getPrimaries().setNamed(::ColorPrimaries::BT2020);
      break;
    default:
      return -1;
    }
    auto curve = described.getTransfer();
    switch (transfer) {
    case DESKTOP_WINDOW_TRANSFER_SRGB:
      curve.setSrgb();
      break;
    case DESKTOP_WINDOW_TRANSFER_LINEAR:
      curve.setLinear();
      break;
    case DESKTOP_WINDOW_TRANSFER_GAMMA22:
      curve.setGamma22();
      break;
    case DESKTOP_WINDOW_TRANSFER_BT1886:
      curve.setBt1886();
      break;
    case DESKTOP_WINDOW_TRANSFER_PARAMETRIC: {
      auto list = curve.initParametric(7);
      for (unsigned index = 0; index < 7; ++index) {
        list.set(index, parameters[index]);
      }
      break;
    }
    case DESKTOP_WINDOW_TRANSFER_PQ:
    case DESKTOP_WINDOW_TRANSFER_HLG: {
      auto luminances = transfer == DESKTOP_WINDOW_TRANSFER_PQ ? curve.initPq() : curve.initHlg();
      luminances.setReferenceWhite(parameters[0]);
      luminances.setPeak(parameters[1]);
      break;
    }
    case DESKTOP_WINDOW_TRANSFER_EXTENDED_SRGB:
      curve.setExtendedSrgb(parameters[0]);
      break;
    default:
      return -1;
    }
    return request.send().wait().ok() ? 0 : -1;
  } catch (const std::exception &) {
    return -1;
  }
}

int desktop_window_surface_release(desktop_window_surface *surface, uint32_t buffer) {
  if (!surface) {
    return -1;
  }
  try {
    auto request = surface->window.releaseRequest();
    request.setBuffer(buffer);
    return request.send().wait().ok() ? 0 : -1;
  } catch (const std::exception &) {
    return -1;
  }
}

int desktop_window_surface_commit(desktop_window_surface *surface, uint32_t buffer, uint32_t scale,
                                  uint32_t generation, uint32_t width, uint32_t height,
                                  const desktop_window_rectangle *damage, size_t damage_count,
                                  desktop_window_timing *timing, uint32_t *released,
                                  size_t capacity, size_t *released_count) {
  if (!surface || (damage_count && !damage) || (capacity && !released) || !released_count) {
    return -1;
  }
  *released_count = 0;
  try {
    auto rectangles = window::clippedDamage(damage, damage_count, width, height);
    auto request = surface->window.commitRequest();
    request.setBuffer(buffer);
    request.setScale(scale);
    request.setGeneration(generation);
    auto list = request.initDamage(static_cast<unsigned>(rectangles.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list[index].setX(rectangles[index].x);
      list[index].setY(rectangles[index].y);
      list[index].setWidth(rectangles[index].width);
      list[index].setHeight(rectangles[index].height);
    }
    if (timing) {
      request.setTarget(timing->target);
      request.setRelative((timing->flags & DESKTOP_WINDOW_TIMING_RELATIVE) != 0);
      request.setNearest((timing->flags & DESKTOP_WINDOW_TIMING_NEAREST) != 0);
    }
    auto answer = request.send().wait();
    if (!answer.ok()) {
      return (answer.status() == SystemCallError::kInvalid) ? DESKTOP_WINDOW_RECONFIGURED : -1;
    }
    for (auto identifier : answer.results().getReleased()) {
      if (*released_count < capacity) {
        released[(*released_count)++] = identifier;
      }
    }
    if (timing) {
      timing->shown = answer.results().getShown();
      timing->deadline = answer.results().getDeadline();
    }
    return 0;
  } catch (const std::exception &) {
    return -1;
  }
}
