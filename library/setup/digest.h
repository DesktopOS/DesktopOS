/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SHA-256 and hexadecimal
 *   Desktop Setup Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace desktop::setup {

// Bytes as lowercase hexadecimal digits.
std::string hex(const uint8_t *bytes, size_t size);

// The SHA-256 of `contents`, as lowercase hexadecimal digits. Empty if libcrypto failed.
std::string sha256(const std::vector<uint8_t> &contents);
} // namespace desktop::setup
