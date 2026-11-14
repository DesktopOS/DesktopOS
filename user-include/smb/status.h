/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   NTSTATUS codes
 *   Desktop SMB Client
 **********************************************************/
#pragma once
#include <stdint.h>

// The NTSTATUS codes a server answers with ([MS-ERREF] 2.3.1), and those this client reports for
// failures of its own, such as a lost connection, so a caller has one kind of result to look at.
namespace desktop::smb {

using Status = uint32_t;

inline constexpr Status kSuccess = 0x00000000;
inline constexpr Status kPending = 0x00000103;
inline constexpr Status kNotifyCleanup = 0x0000010b;
inline constexpr Status kNotifyEnumDirectory = 0x0000010c;
inline constexpr Status kBufferOverflow = 0x80000005;
inline constexpr Status kNoMoreFiles = 0x80000006;
inline constexpr Status kStoppedOnSymlink = 0x8000002d;
inline constexpr Status kInvalidInfoClass = 0xc0000003;
inline constexpr Status kInfoLengthMismatch = 0xc0000004;
inline constexpr Status kInvalidHandle = 0xc0000008;
inline constexpr Status kInvalidParameter = 0xc000000d;
inline constexpr Status kNoSuchFile = 0xc000000f;
inline constexpr Status kInvalidDeviceRequest = 0xc0000010;
inline constexpr Status kEndOfFile = 0xc0000011;
inline constexpr Status kMoreProcessingRequired = 0xc0000016;
inline constexpr Status kNoMemory = 0xc0000017;
inline constexpr Status kAccessDenied = 0xc0000022;
inline constexpr Status kBufferTooSmall = 0xc0000023;
inline constexpr Status kObjectNameInvalid = 0xc0000033;
inline constexpr Status kObjectNameNotFound = 0xc0000034;
inline constexpr Status kObjectNameCollision = 0xc0000035;
inline constexpr Status kObjectPathNotFound = 0xc000003a;
inline constexpr Status kSharingViolation = 0xc0000043;
inline constexpr Status kQuotaExceeded = 0xc0000044;
inline constexpr Status kFileLockConflict = 0xc0000054;
inline constexpr Status kLockNotGranted = 0xc0000055;
inline constexpr Status kDeletePending = 0xc0000056;
inline constexpr Status kNoSuchUser = 0xc0000064;
inline constexpr Status kWrongPassword = 0xc000006a;
inline constexpr Status kLogonFailure = 0xc000006d;
inline constexpr Status kAccountRestriction = 0xc000006e;
inline constexpr Status kInvalidLogonHours = 0xc000006f;
inline constexpr Status kPasswordExpired = 0xc0000071;
inline constexpr Status kAccountDisabled = 0xc0000072;
inline constexpr Status kDiskFull = 0xc000007f;
inline constexpr Status kInsufficientResources = 0xc000009a;
inline constexpr Status kMediaWriteProtected = 0xc00000a2;
inline constexpr Status kIoTimeout = 0xc00000b5;
inline constexpr Status kFileIsADirectory = 0xc00000ba;
inline constexpr Status kNotSupported = 0xc00000bb;
inline constexpr Status kBadNetworkPath = 0xc00000be;
inline constexpr Status kInvalidNetworkResponse = 0xc00000c3;
inline constexpr Status kNetworkNameDeleted = 0xc00000c9;
inline constexpr Status kBadNetworkName = 0xc00000cc;
inline constexpr Status kRequestNotAccepted = 0xc00000d0;
inline constexpr Status kNotSameDevice = 0xc00000d4;
inline constexpr Status kDirectoryNotEmpty = 0xc0000101;
inline constexpr Status kNotADirectory = 0xc0000103;
inline constexpr Status kNameTooLong = 0xc0000106;
inline constexpr Status kCancelled = 0xc0000120;
inline constexpr Status kCannotDelete = 0xc0000121;
inline constexpr Status kFileClosed = 0xc0000128;
inline constexpr Status kUserSessionDeleted = 0xc0000203;
inline constexpr Status kConnectionDisconnected = 0xc000020c;
inline constexpr Status kConnectionReset = 0xc000020d;
inline constexpr Status kPasswordMustChange = 0xc0000224;
inline constexpr Status kNotFound = 0xc0000225;
inline constexpr Status kAccountLockedOut = 0xc0000234;
inline constexpr Status kConnectionRefused = 0xc0000236;
inline constexpr Status kNetworkUnreachable = 0xc000023c;
inline constexpr Status kHostUnreachable = 0xc000023d;
inline constexpr Status kNetworkSessionExpired = 0xc000035c;
inline constexpr Status kInvalidSignature = 0xc000a000;

// Codes in this range are reported by this client, never sent by a server: [MS-ERREF]'s customer
// bit (0x20000000) marks a code as not Microsoft's.
inline constexpr Status kNameNotResolved = 0xe0000001;
inline constexpr Status kDialectRefused = 0xe0000002;
inline constexpr Status kNoPassword = 0xe0000003;

inline constexpr bool failed(Status status) { return (status >> 30) == 3; }

// What a status means, in a few words, or null for one this client does not name.
const char *describe(Status status);
} // namespace desktop::smb
