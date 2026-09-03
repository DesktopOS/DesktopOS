/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   A mounted volume and everything served out of it
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <base/pager.h>
#include <base/port.h>
#include <base/system/handle.h>
#include <filesystem/format.h>
#include <memory>
#include <string>
#include <vector>

namespace desktop::filesystem {

// One mounted volume: a format that says where bytes are, a reader that moves them, and the pages
// of every file anything has opened.
//
// **The pages are the cache.** A file is a pageset this volume is the pager for, and reading the
// file is mapping it and touching memory. Two openings of one file are handed the same pageset, so
// there is one copy of a file's pages however many programs are looking at it -- which is the whole
// of the caching model, and the reason a file is keyed by what the format calls it rather than by
// the channel it was opened on.
//
// Nothing here is ever destroyed yet. A directory or a file handed out is reachable for as long as
// the caller holds its channel, and collecting one needs the kernel to have dropped its pages
// first, which is the phase that adds reclaim. This process ends when the machine has no further
// use for it, and what it holds goes with it.
class Export Volume {
public:
  Volume(base::Executor &executor, std::unique_ptr<Format> format, std::unique_ptr<Reader> reader);
  ~Volume();

  Volume(const Volume &) = delete;
  Volume &operator=(const Volume &) = delete;

  // Probes the format, reads the root directory, and starts answering pager requests. False for a
  // volume this format cannot read, which is how mounting chooses one.
  //
  // A volume arrives as writable as its device allows, because this is where probing happens and a
  // probe has no business deciding what a mount will be for. restrict() below is how a mount that
  // wants less says so.
  base::Async<bool> mount();

  // Makes it read-only, which cannot be undone. Probing a volume mounts it, so the access a mount
  // wants is settled after the fact -- and it can only ever be narrowed, because a caller already
  // holding a writable handle cannot be told to give it back.
  void restrict();

  // Whether nothing may change this volume. What that gates is every write path here -- and, so
  // that a mistake in one of them cannot reach the disk anyway, the pageset handles this hands out
  // carry no write right, so the kernel refuses a writable mapping of them.
  bool readOnly() const;

  const std::string &label() const;
  const std::string &identifier() const;

  // What the format calls itself, which is what `mount` prints. The format's own claim rather than
  // the name the service was started under: those agree today, and one of them is the answer while
  // the other is a string for a log.
  const char *format() const;

  // How much room it has. False for a format that cannot say.
  base::Async<bool> space(Space &into);

  // A channel speaking Directory, rooted at the volume's root. A fresh one per caller, for the
  // reason every provider in this system gives: a channel end is one endpoint.
  ChannelHandle serveRoot();

  // Keeping the volume as it is, and what has been kept. A format that keeps nothing answers false
  // to the first and an empty list to the second -- see the note on Format::snapshot.
  base::Async<bool> snapshot(const std::string &name);
  base::Async<bool> listSnapshots(std::vector<std::string> &into);
  base::Async<bool> forgetSnapshot(const std::string &name);

  // Immediately takes a removable volume offline. Dirty cache is discarded, mapped pages are
  // revoked and existing directory and file channels remain only to answer kCanceled.
  void detach();

  // Everything this holds, out of line so that the header costs its includers nothing but the base
  // library and the format contract. Named here rather than hidden because the services it serves
  // are written against it.
  struct State;

private:
  std::unique_ptr<State> state_;
};
} // namespace desktop::filesystem
