/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bar items on the wire
 *   Desktop Bar Library
 **********************************************************/
#pragma once
#include <bar/item.h>
#include <baritem.capnp.h>
#include <desktop/export.h>

// The plain values of <bar/item.h> to and from the BarItem interface's structures.
namespace desktop::bar {

Export void write(const State &state, ::BarItem::State::Builder into);
Export State read(::BarItem::State::Reader from);

Export void write(const Form &form, ::BarItem::Form::Builder into);
Export Form read(::BarItem::Form::Reader from);

Export void write(const std::vector<Value> &values, ::capnp::List<::BarItem::Value>::Builder into);
Export std::vector<Value> read(::capnp::List<::BarItem::Value>::Reader from);

} // namespace desktop::bar
