// Empty: the C library has no resolver header, and nothing compiled uses what it declares.
// compats.c includes it for its own b64_ntop (HAVE_B64_NTOP 0), and socket.c resolves names with
// getaddrinfo.
#pragma once
