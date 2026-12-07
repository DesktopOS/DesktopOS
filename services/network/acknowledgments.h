/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Merging TCP acknowledgments
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <cstdint>
#include <span>

// lwIP acknowledges every second segment as it takes each one in, so a batch of frames from a fast
// download makes a batch of acknowledgments in which each says everything the ones before it said.
// Interface::linkOutput sends only the last of those still waiting to be sent. It matters most to a
// radio, which shares the air between what it sends and what it receives. See
// services/network.md#the-network-service.

namespace desktop::network {

// What sending `newer` does to `older`, an Ethernet frame sent before it and still waiting.
enum class Supersedes {
  // They are unrelated, so a frame before `older` may still be one that `newer` supersedes.
  kUnrelated,
  // Both belong to one connection, but `older` has to be sent, and so does anything before it.
  kNo,
  // `older` is an acknowledgment that says nothing `newer` does not, so `newer` may go in its
  // place.
  kYes,
};

// Whether `frame` is nothing but a TCP acknowledgment: no data, no options, such as the blocks a
// selective acknowledgment carries, and no flag but ACK.
bool isPlainAcknowledgment(std::span<const uint8_t> frame);

// `newer` is a plain acknowledgment. Only one that acknowledges more data supersedes another: the
// same number twice is how a receiver says a segment is missing.
Supersedes supersedes(std::span<const uint8_t> newer, std::span<const uint8_t> older);
} // namespace desktop::network
