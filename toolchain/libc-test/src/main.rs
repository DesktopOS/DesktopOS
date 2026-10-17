// *********************************************************
// *   Desktop Operating System
// *   Copyright (C) Andrew Harper
// *   SPDX-License-Identifier: MIT
// *
// *   libc crate check
// *********************************************************

//! The check build.rs generates: run on DesktopOS, it compares what the libc crate says about each
//! type, constant and function with what the C library's headers say, prints each difference, and
//! exits non-zero if there were any.
#![allow(deprecated)]

#[allow(unused_imports)]
use libc::*;

include!(concat!(env!("OUT_DIR"), "/ctest_output.rs"));
