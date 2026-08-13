/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Symbol visibility
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once

// First party code is compiled -fvisibility=hidden, so a symbol something outside the library it is
// built into has to resolve says so here. Marking the export rather than hiding the rest is what
// keeps the list of them finite and readable: everything is private until a line of code says
// otherwise.
//
// It costs nothing while a program is one static image -- visibility is a statement about a dynamic
// symbol table, and there is not one yet -- and it is what the eventual shared build is made of.
//
// This does not reach mlibc, which is compiled as upstream compiles it. The C library's public
// names are the C ABI the base library exists to provide, and the flag cannot tell them apart from
// its own internals; a version script at the link is what separates those two.
#define Export __attribute__((__visibility__("default")))

// The opposite, for something that would otherwise be exported. The compiler emits references to
// __dso_handle as hidden, so its definition has to be one.
#define Hidden __attribute__((__visibility__("hidden")))
