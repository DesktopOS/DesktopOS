/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A touchpad's or touchscreen's HID function
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "contacts.h"
#include "report.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <base/waiters.h>
#include <cstdint>
#include <deque>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <string>

// A HID function that reports contacts, as its class driver reads it: the layout of its reports,
// the modes it is put in, and the frames it has sent until a reader takes them. HidTouchpad and
// HidTouchscreen share it and differ in what they publish. See drivers/i2c.md.
namespace desktop::hid {
struct ContactDevice {
  ContactDevice(base::Executor &executor, std::string name, base::Channel channel);

  std::string name;
  base::rpc::Client transport;
  rpc::HidDevice::Client hid;

  ReportMap reports;
  ContactLayout layout;
  bool online = false;

  std::deque<ContactFrame> frames;

  // When each frame's last report arrived, in the same order.
  std::deque<uint64_t> arrivals;

  // Reads waiting for a frame, woken when one is queued and when the device goes.
  base::Waiters ready;

  void signal() { ready.notify(); }
  void pop() {
    frames.pop_front();
    arrivals.pop_front();
  }
};

// Reads the report descriptor and finds the contacts of the application collection with `usage`,
// a touch pad or a touch screen, then reads the capabilities feature where there is one. False when
// the device has no such collection.
base::Async<bool> describeContacts(ContactDevice &device, uint16_t usage);

// Sets Input Mode to `mode`, so the device reports contacts rather than mouse motion, and turns on
// Selective Reporting's switches, where it has them. A device forgets both with its power, so they
// are set again after waking.
base::Async<bool> selectModes(ContactDevice &device, int32_t mode);

// Reads reports from the transport until it goes away or `online` is cleared, gathering them into
// frames.
base::Task pumpContacts(ContactDevice &device);
} // namespace desktop::hid
