/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A mounted volume and everything served out of it
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <base/pager.h>
#include <base/port.h>
#include <base/system/handle.h>
#include <filesystem/format.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace desktop::filesystem {

// Mounted format, block reader and file cache. Opens of the same inode share a pager
// pageset. The kernel may reclaim its clean pages and request them again on demand.
class Export Volume {
public:
  Volume(base::Executor &executor, std::unique_ptr<Format> format, std::unique_ptr<Reader> reader);
  ~Volume();

  Volume(const Volume &) = delete;
  Volume &operator=(const Volume &) = delete;

  // Probes the format, reads the root directory, and starts serving pager requests. False if this
  // format cannot read the volume, which is how mounting selects a format.
  //
  // The volume starts as writable as its device allows; probing does not decide the mount's access.
  // restrict() narrows it.
  base::Async<bool> mount();

  // Makes the volume read-only, permanently. Access is settled after probing, and can only be
  // narrowed, since callers already holding writable handles cannot be made to give them back.
  void restrict();

  // Whether the volume is read-only. This gates every write path here, and as a safeguard the
  // pageset handles given out lack write rights, so the kernel refuses writable mappings.
  bool readOnly() const;

  const std::string &label() const;
  const std::string &identifier() const;
  std::string seal() const;

  // The format's verify(), run by the first caller; later callers get its answer, and callers
  // arriving while it runs wait for it. Mounting calls this before serving the volume's root.
  base::Async<bool> verify();

  // Whether the volume is encrypted and has not been given its key; see Format::locked. A locked
  // volume was probed but not opened: mount() recognized it and served nothing.
  bool locked() const;

  // Whether the volume was made to hold a person's files; see Format::userVolume.
  bool userVolume() const;

  // Gives a locked volume the key of one of its generations, and once it has the one that opens
  // it, opens it as mount() opens an unlocked one. False if the key does not open it, or it opens
  // and its root cannot be read.
  base::Async<bool> unlock(uint16_t generation, const std::vector<uint8_t> &key);

  // The volume's key area, and replacing it; see Format::readKeyArea.
  base::Async<bool> readKeyArea(std::vector<uint8_t> &into);
  base::Async<bool> writeKeyArea(const std::vector<uint8_t> &from);

  // Gives the volume a new identity; see Format::renewIdentity.
  base::Async<bool> renewIdentity();

  // Marks the volume as a user volume, or no longer one; see Format::setUserVolume.
  base::Async<bool> setUserVolume(bool userVolume);

  // Gives the volume another label; see Format::setLabel.
  base::Async<SystemCallError> setLabel(const std::string &label);

  // Starts converting the volume to key generation `generation` under `key`, or to the clear with
  // generation zero and no key, and goes on with it in the background once whatever was being
  // written when it started has been written back; and how the volume is encrypted now. See
  // Format::convert and Format::encryption.
  base::Async<bool> convert(uint16_t generation, const std::vector<uint8_t> &key);
  bool encryption(Encryption &into) const;

  // The format's name, as `mount` prints it. The format's own claim rather than the service's name;
  // they agree today, but this is the authoritative one.
  const char *format() const;

  // Free space. False if the format cannot say.
  base::Async<bool> space(Space &into);

  // A new Directory channel rooted at the volume's root, one per caller, since a channel end is a
  // single endpoint.
  ChannelHandle serveRoot();

  // Has File.copyRange copy into this volume's files from those of other volumes too, which this
  // process serves on the same executor and Format::copyRange() takes the formats of. `others` is
  // asked for them at each copy from a file that is not this volume's.
  void copyAlsoFrom(std::function<std::vector<Volume *>()> others);

  // Goes over the whole volume now, checking every block and repairing what can be; false for a
  // format that does not scrub. See Format::scrub.
  base::Async<bool> scrub(ScrubReport &into);

  // Repairs a volume this has not mounted, and then lets go of its device, never having served it.
  // See Format::repair.
  base::Async<bool> repair(bool holes, ScrubReport &into);

  // Takes, lists, forgets and reverts to snapshots, written back first, as Format::snapshot and
  // the rest do. kNoCall from a format without snapshots, and kAccessDenied for a volume that is
  // locked, or read-only and not a replica, which takes no snapshot but forgets and reverts.
  base::Async<SystemCallError> snapshot(const std::string &name);
  base::Async<bool> listSnapshots(std::vector<SnapshotInfo> &into);
  base::Async<SystemCallError> forgetSnapshot(const std::string &name);
  base::Async<SystemCallError> revert(const std::string &name);

  // A format reading the snapshot `name` as a volume of its own, for a Volume over another reader
  // of the same device to serve; see Format::openSnapshot.
  base::Async<SystemCallError> openSnapshot(const std::string &name, std::unique_ptr<Format> &into);

  // A stream of a snapshot, and receiving one, which makes the volume a replica: read-only from
  // then on, with every file and directory served before answering kCanceled and the root served
  // afresh. Forgetting snapshots, reverting and scrubbing still write a replica. See Format::send
  // and Format::receive, and services/storage.md#sending-and-receiving.
  base::Async<SystemCallError> send(const std::string &name, const std::string &from,
                                    std::unique_ptr<Sending> &into);
  base::Async<SystemCallError> receive(Incoming &from, std::string &snapshot);
  bool replica(Replica &into) const;

  // Writes every dirty page and the format's metadata to the device and waits for the device
  // barrier: fsync() for the whole volume.
  //
  // True without doing anything for a read-only volume. False means a write did not land; it is
  // reported rather than retried, since the caller is deciding whether it is safe to stop.
  base::Async<bool> flush();

  // The paths, from the root, of what is being written on the volume now; see FileSystem.writing.
  std::vector<std::string> writing() const;

  // Writes the volume back, letting nothing change it meanwhile, and then detaches it. False if
  // something could not be written, which leaves it as it was.
  base::Async<bool> eject();

  // Immediately takes a removable volume offline. Dirty cache is discarded, mapped pages are
  // revoked and existing directory and file channels remain only to answer kCanceled.
  void detach();

  // Out of line so this header only costs includers the base library and the format interface.
  // Named because the services it serves are written against it.
  struct State;

private:
  // What mount() does once the volume can be read: reads its root and starts serving it.
  base::Async<bool> open();

  std::unique_ptr<State> state_;
};
} // namespace desktop::filesystem
