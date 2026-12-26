/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boost.JSON
 *   Desktop Loader
 **********************************************************/

// The whole of boost::json, compiled once. The library is header-only in the sense that it ships no
// binary, not in the sense that every translation unit may have it: src.hpp is the out-of-line half
// and belongs in exactly one, which is this file and nothing else.
//
// Alone in a file of its own so that what it costs is one object rather than a share of every
// object the Loader builds, and so that the warnings a large third-party header set produces are
// not mixed in with ours.
#include <boost/json/src.hpp>

// Boost.Charconv's compiled half, which Boost.JSON writes numbers with.
#include <to_chars.cpp>
