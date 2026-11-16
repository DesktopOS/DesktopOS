/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Recent documents
 *   Desktop Open Library
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <desktop/export.h>
#include <string>
#include <vector>

// This application's recent documents: the files and folders a file dialog, a drop or an opening
// gave it, which the Open service gives it again on asking, so an Open Recent menu needs nothing
// the application keeps itself. See services/open.md#recent-documents.
namespace desktop::open {

struct RecentFile {
  // An absolute path, which the program sees once recentDocuments answers.
  std::string path;

  // Whether the program may change it.
  bool write = false;

  bool operator==(const RecentFile &) const = default;
};

// This application's recent documents, most recently given first, each given to it again by the
// time this answers. Empty when there are none, the program is not an application, or the Open
// service could not be asked.
Export base::Async<std::vector<RecentFile>> recentDocuments(base::Executor &executor);

// Forgets `path` from this application's recent documents, or every one of them when `path` is
// empty. False when nothing was forgotten or the service could not be asked.
Export base::Async<bool> forgetRecent(base::Executor &executor, std::string path);
} // namespace desktop::open
