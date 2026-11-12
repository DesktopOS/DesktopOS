/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Telnet protocol's codes
 *   toybox port
 **********************************************************/
#pragma once

// A BSD header the C library does not have. telnet uses these, and only these: the commands of RFC
// 854 and 855 and the options it negotiates, from RFC 857 (echo), 858 (suppress go-ahead), 1091
// (terminal type) and 1073 (window size).
#define IAC 255
#define DONT 254
#define DO 253
#define WONT 252
#define WILL 251
#define SB 250
#define SE 240

#define TELOPT_ECHO 1
#define TELOPT_SGA 3
#define TELOPT_TTYPE 24
#define TELOPT_NAWS 31

#define TELQUAL_IS 0
#define TELQUAL_SEND 1
