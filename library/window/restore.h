/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A window's restore record on the wire
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <restore.capnp.h>
#include <window/restore.h>

namespace desktop::window {

inline void write(const Restore &restore, ::RestoreRecord::Builder into) {
  auto text = [](const std::string &value) {
    return capnp::Text::Reader(value.data(), value.size());
  };
  into.setId(text(restore.id));
  into.setUrl(text(restore.url));
  auto arguments = into.initArguments(static_cast<unsigned>(restore.arguments.size()));
  for (unsigned index = 0; index < arguments.size(); ++index) {
    arguments.set(index, text(restore.arguments[index]));
  }
  auto files = into.initFiles(static_cast<unsigned>(restore.files.size()));
  for (unsigned index = 0; index < files.size(); ++index) {
    files[index].setPath(text(restore.files[index].path));
    files[index].setLine(restore.files[index].line);
    files[index].setColumn(restore.files[index].column);
  }
}

inline Restore read(::RestoreRecord::Reader from) {
  auto text = [](capnp::Text::Reader value) { return std::string(value.cStr(), value.size()); };
  Restore restore;
  restore.id = text(from.getId());
  restore.url = text(from.getUrl());
  // One past the most is enough for acceptable() to refuse a list of any length.
  for (unsigned index = 0; (index < from.getArguments().size()) &&
                           (index <= static_cast<unsigned>(kMaximumRestoreArguments));
       ++index) {
    restore.arguments.push_back(text(from.getArguments()[index]));
  }
  for (unsigned index = 0;
       (index < from.getFiles().size()) && (index <= static_cast<unsigned>(kMaximumRestoreFiles));
       ++index) {
    auto file = from.getFiles()[index];
    restore.files.push_back({text(file.getPath()), file.getLine(), file.getColumn()});
  }
  return restore;
}
} // namespace desktop::window
