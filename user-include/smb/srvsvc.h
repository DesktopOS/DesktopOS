/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Listing a server's shares
 *   Desktop SMB Client
 **********************************************************/
#pragma once
#include <smb/wire.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The DCE/RPC a share listing takes ([C706] 12.6, [MS-RPCE] 2.2.2): binding the srvsvc interface
// on the pipe of that name and calling NetrShareEnum at level 1 ([MS-SRVS] 3.1.4.8), in NDR.
// Session::shares in <smb/client.h> carries these over IPC$. Free of the executor, so the build
// machine tests the encoding.
namespace desktop::smb::srvsvc {

// The pipe the interface is reached through, relative to IPC$.
inline constexpr std::string_view kPipe = "srvsvc";

// The largest fragment either side sends.
inline constexpr uint16_t kFragment = 4280;

// The bind PDU for srvsvc 3.0 over NDR.
Bytes bind(uint32_t callId);

// Whether `pdu` is a bind_ack accepting it.
bool bound(std::span<const uint8_t> pdu);

// The request PDU for NetrShareEnum at level 1, naming the server as `server`.
bool enumerate(uint32_t callId, std::string_view server, Bytes &into);

// How many bytes the fragments at the start of `pdus` take, through the one marked last, or zero
// if they do not all fit yet.
size_t complete(std::span<const uint8_t> pdus);

struct Listed {
  std::string name;
  std::string remark;
  uint32_t type = 0;
};

// The shares a response to enumerate() lists, from its fragments joined in `pdus`. `error` is the
// call's WERROR, or the fault's status when the server faulted it. False if the PDUs cannot be
// read.
bool shares(std::span<const uint8_t> pdus, std::vector<Listed> &into, uint32_t &error);
} // namespace desktop::smb::srvsvc
