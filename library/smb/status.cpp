/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   NTSTATUS codes
 *   Desktop SMB Client
 **********************************************************/
#include <smb/status.h>

namespace desktop::smb {

const char *describe(Status status) {
  switch (status) {
  case kSuccess:
    return "success";
  case kNoMoreFiles:
    return "no more files";
  case kInvalidParameter:
    return "the server refused a parameter";
  case kNoSuchFile:
  case kObjectNameNotFound:
    return "no such file";
  case kObjectPathNotFound:
    return "no such directory";
  case kEndOfFile:
    return "end of file";
  case kAccessDenied:
    return "access denied";
  case kObjectNameInvalid:
    return "the server refused the name";
  case kObjectNameCollision:
    return "the name exists";
  case kSharingViolation:
    return "the file is in use";
  case kQuotaExceeded:
    return "quota exceeded";
  case kDeletePending:
    return "the file is being removed";
  case kNoSuchUser:
  case kWrongPassword:
  case kLogonFailure:
    return "the server refused the user name or password";
  case kAccountRestriction:
  case kInvalidLogonHours:
    return "the account may not log on now";
  case kPasswordExpired:
  case kPasswordMustChange:
    return "the password must be changed";
  case kAccountDisabled:
    return "the account is disabled";
  case kAccountLockedOut:
    return "the account is locked out";
  case kDiskFull:
    return "the share is full";
  case kMediaWriteProtected:
    return "the share is read-only";
  case kIoTimeout:
    return "the server did not answer in time";
  case kFileIsADirectory:
    return "it is a directory";
  case kNotSupported:
    return "the server does not support it";
  case kBadNetworkPath:
  case kBadNetworkName:
    return "no such share";
  case kInvalidNetworkResponse:
    return "the server's answer could not be read";
  case kNetworkNameDeleted:
    return "the share was removed";
  case kDirectoryNotEmpty:
    return "the directory is not empty";
  case kNotADirectory:
    return "not a directory";
  case kNameTooLong:
    return "the name is too long";
  case kCancelled:
    return "cancelled";
  case kUserSessionDeleted:
  case kNetworkSessionExpired:
    return "the server ended the session";
  case kConnectionDisconnected:
  case kConnectionReset:
    return "the connection was lost";
  case kConnectionRefused:
    return "the server refused the connection";
  case kNetworkUnreachable:
  case kHostUnreachable:
    return "the server cannot be reached";
  case kInvalidSignature:
    return "a message's signature was wrong";
  case kNameNotResolved:
    return "the server's name was not found";
  case kDialectRefused:
    return "the server does not speak SMB 3.1.1";
  case kNoPassword:
    return "no password is kept for the login";
  default:
    return nullptr;
  }
}
} // namespace desktop::smb
