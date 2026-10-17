// *********************************************************
// *   Desktop Operating System
// *   Copyright (C) Andrew Harper
// *   SPDX-License-Identifier: MIT
// *
// *   Rust SDK fixture
// *********************************************************

//! A program cargo builds for the DesktopOS target and links with the SDK's desktop-cc, as a port
//! written in Rust is built. It uses only `core`, the C library and the startup the driver adds:
//! `main` is the C library's entry point, as it is for a C program. It prints a line built with
//! `core::fmt`, reaching a 128-bit division in compiler-builtins and a table of string slices
//! whose addresses the link fills in, and exits 0 if the line came out as expected.
#![no_std]
#![no_main]

use core::ffi::{CStr, c_char, c_int};
use core::fmt::Write;

unsafe extern "C" {
    fn write(descriptor: c_int, buffer: *const u8, count: usize) -> isize;
    fn abort() -> !;
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    unsafe { abort() }
}

/// `core` is built to unwind, so its unwind tables name a personality routine, which `std`
/// would supply. Nothing here unwinds: a panic aborts.
#[unsafe(no_mangle)]
extern "C" fn rust_eh_personality() {}

/// A line of output, formatted into a fixed buffer since there is no allocator.
struct Line {
    bytes: [u8; 256],
    length: usize,
}

impl Write for Line {
    fn write_str(&mut self, text: &str) -> core::fmt::Result {
        let end = self.length + text.len();
        if end > self.bytes.len() {
            return Err(core::fmt::Error);
        }
        self.bytes[self.length..end].copy_from_slice(text.as_bytes());
        self.length = end;
        Ok(())
    }
}

static WORDS: [&str; 3] = ["core", "and", "the C library"];

const EXPECTED: &str = "RustFixture: core and the C library, \
    340282366920938463463374607431768211455 / 3 = 113427455640312821154458202477256070485, argument ";

#[unsafe(no_mangle)]
extern "C" fn main(argc: c_int, argv: *const *const c_char) -> c_int {
    // Through a volatile read, so the division happens here rather than in the compiler.
    let dividend = unsafe { core::ptr::read_volatile(&u128::MAX) };
    let argument = if argc > 1 {
        unsafe { CStr::from_ptr(*argv.add(1)) }.to_str().unwrap_or("?")
    } else {
        "none"
    };

    let mut line = Line { bytes: [0; 256], length: 0 };
    let formatted = writeln!(
        line,
        "RustFixture: {} {} {}, {} / 3 = {}, argument {}",
        WORDS[0],
        WORDS[1],
        WORDS[2],
        dividend,
        dividend / 3,
        argument
    );
    if formatted.is_err() {
        return 2;
    }

    let written = unsafe { write(1, line.bytes.as_ptr(), line.length) };
    if written != line.length as isize {
        return 3;
    }
    if !line.bytes[..line.length].starts_with(EXPECTED.as_bytes()) {
        return 1;
    }
    0
}
