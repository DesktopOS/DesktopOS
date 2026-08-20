/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Service manifests
 *   Desktop Loader
 **********************************************************/
#pragma once
#include <string>
#include <vector>

namespace loader {

// One program and the services it provides, as a manifest in the boot archive declares them.
//
//     {
//       "program": "TestService",
//       "services": ["testservice"]
//     }
//
// `program` is one logical name rather than a path. The Loader resolves it directly within
// /Desktop/Services, so what can be started is still what was packed at build time without making
// archive layout part of a service declaration.
//
// Declared rather than registered, which is the point of the arrangement. What services exist is
// known before any of them runs, so the Loader can start one because somebody asked for it rather
// than having to have been told about it first -- and so that permissions and whatever else a
// service needs said about it have somewhere to be said that is not code.
struct Declaration {
  std::string program;
  std::vector<std::string> services;
};

// Reads one manifest. False, with `error` saying why, if it is not one.
//
// The text is the archive payload in place: mkbootarchive guarantees a zero byte after every
// payload precisely so that a text entry can be handed to a parser without being copied somewhere
// null terminated first.
//
// A key the manifest does not define is an error rather than something skipped. A misspelled
// attribute that is quietly ignored is a service running with a default nobody chose, and the whole
// reason for declaring this rather than writing it is that what a service may do should be visible.
bool parseManifest(const char *text, Declaration &declaration, std::string &error);
} // namespace loader
