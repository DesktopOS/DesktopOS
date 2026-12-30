/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Serving a touchpad's frames
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "contactqueue.h"

#include <algorithm>
#include <base/async.h>
#include <base/rpc/server.h>
#include <cstdint>
#include <touchpad.capnp.h>
#include <touchpad.rpc.h>

namespace desktop::hid {
// The Touchpad interface over a queue, for a driver to serve each of its callers with.
class TouchpadService : public rpc::Touchpad::Service {
public:
  TouchpadService(ContactQueue &queue, const ContactSurface &surface)
      : queue_(queue), surface_(surface) {}

  base::rpc::Handled describe(DescribeContext context) override {
    context.results().setWidth(surface_.width);
    context.results().setHeight(surface_.height);
    context.results().setWidthMicrometers(surface_.widthMicrometers);
    context.results().setHeightMicrometers(surface_.heightMicrometers);
    context.results().setContacts(surface_.contacts);
    context.results().setClickpad(surface_.clickpad);
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    constexpr uint32_t kBatch = 64;
    auto wanted = std::min(context.params().getCount(), kBatch);
    while (wanted && queue_.frames.empty()) {
      if (!queue_.online) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }

      co_await queue_.ready;
    }

    auto count = std::min<size_t>(wanted, queue_.frames.size());
    auto frames = context.results().initFrames(static_cast<unsigned>(count));
    for (unsigned i = 0; i < count; ++i) {
      const auto &frame = queue_.frames.front();
      frames[i].setTime(frame.time);
      frames[i].setArrived(queue_.arrivals.front());
      frames[i].setButton(frame.button);
      auto contacts = frames[i].initContacts(static_cast<unsigned>(frame.contacts.size()));
      for (unsigned j = 0; j < frame.contacts.size(); ++j) {
        const auto &contact = frame.contacts[j];
        contacts[j].setIdentifier(contact.identifier);
        contacts[j].setX(contact.x);
        contacts[j].setY(contact.y);
        contacts[j].setTouching(contact.touching);
        contacts[j].setFinger(contact.finger);
      }
      queue_.pop();
    }

    context.reply();
    co_return;
  }

private:
  ContactQueue &queue_;
  const ContactSurface &surface_;
};
} // namespace desktop::hid
