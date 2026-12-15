/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPU service clients
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/pageset.h>
#include <base/process.h>
#include <cstdint>
#include <memory>
#include <string>

namespace desktop::gpuservice {

// The process a context's system memory is charged to, shared by the contexts made through one
// connection. Null for the driver's own, whose memory stays the driver's.
using Payer = std::shared_ptr<const base::Process>;

// Charges `pages`, system memory a context allocated, to `payer`: the client pays for what it has
// the driver allocate, so its page limit and the out-of-memory killer count the pages against it
// rather than the driver. A null payer leaves them the driver's. Throws as Pageset::charge does.
inline void charge(const base::Pageset &pages, const Payer &payer) {
  if (payer) {
    pages.charge(payer->handle());
  }
}

// Who opened the connection a context was made through, as the Device Manager names the caller:
// its session in the Loader and its program's name, empty for one the driver cannot name, such as
// the display's accelerator.
struct Client {
  uint64_t session = 0;
  std::string application;
  // Whether the caller may open the display, as only system programs such as the compositor may.
  // Such a client is not limited in contexts and may take what the backend keeps back from the
  // others, as the AMD driver keeps VMIDs and frame buffer memory.
  bool display = false;
  // Whether the caller runs a virtual machine, so its contexts are those of its guest's programs:
  // it may hold more of them, and each program is blamed for its own work (Server::blame).
  bool guest = false;
  // For a guest's context, the program in the guest that made it, as the guest named the context.
  std::string program;
  // The process its contexts' system memory is charged to: the program that opened the gpu
  // device, or the display whose accelerator this is, as the Device Manager passed it on. Null for
  // the manager's own opens, whose memory stays the driver's.
  Payer payer;

  // Whose work the context's is, for the log, the accounting of rings and blame: the application,
  // and for a guest's context its program too, as in "VmWorker/vkcube". Empty for a client the
  // driver cannot name.
  std::string owner() const { return guest ? application + "/" + program : application; }
};
} // namespace desktop::gpuservice
