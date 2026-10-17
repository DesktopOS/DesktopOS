// *********************************************************
// *   Desktop Operating System
// *   Copyright (C) Andrew Harper
// *   SPDX-License-Identifier: MIT
// *
// *   libc crate check: generator
// *********************************************************

//! Generates the check from the libc crate's source and the SDK's headers. ctest expands the crate
//! for the target, writes the Rust half to OUT_DIR, and compiles the C half with the target's C
//! compiler, the SDK's desktop-cc (tools/build-with-cargo.py names it). Everything the crate
//! declares for DesktopOS is checked except what is listed below, each with its reason.

use std::env;
use std::path::PathBuf;

const HEADERS: &[&str] = &[
    "arpa/inet.h",
    "ctype.h",
    "dirent.h",
    "dlfcn.h",
    "errno.h",
    "fcntl.h",
    "fnmatch.h",
    "grp.h",
    "ifaddrs.h",
    "langinfo.h",
    "limits.h",
    "link.h",
    "locale.h",
    "net/if.h",
    "net/if_arp.h",
    "netdb.h",
    "netinet/in.h",
    "netinet/tcp.h",
    "poll.h",
    "pthread.h",
    "pwd.h",
    "sched.h",
    "semaphore.h",
    "signal.h",
    "spawn.h",
    "stdio.h",
    "stdlib.h",
    "string.h",
    "strings.h",
    "sys/auxv.h",
    "sys/epoll.h",
    "sys/file.h",
    "sys/ioctl.h",
    "sys/mman.h",
    "sys/resource.h",
    "sys/select.h",
    "sys/socket.h",
    "sys/stat.h",
    "sys/statvfs.h",
    "sys/sysmacros.h",
    "sys/time.h",
    "sys/times.h",
    "sys/types.h",
    "sys/uio.h",
    "sys/un.h",
    "sys/utsname.h",
    "sys/wait.h",
    "syslog.h",
    "termios.h",
    "time.h",
    "unistd.h",
    "utime.h",
    "wchar.h",
];

// Declared by the shared Unix module for every Unix, but neither declared by the C library's headers
// nor defined in libbase, so a program calling one does not link.
const ABSENT_FUNCTIONS: &[&str] = &["adjtime", "cfsetspeed", "open_wmemstream", "res_init"];

// Declared by the shared Unix module for every Unix but not defined by the C library's <net/if_arp.h>.
const ABSENT_CONSTANTS: &[&str] = &["ATF_COM", "ATF_PERM", "ATF_PUBL", "ATF_USETRAILERS"];

fn main() {
    // The libc crate's source, which ctest reads: the SDK's copy, which tools/build-with-cargo.py
    // names, and which desktop-cargo patches in for crates.io's.
    println!("cargo:rerun-if-env-changed=DESKTOP_LIBC_SOURCE");
    let libc = PathBuf::from(
        env::var("DESKTOP_LIBC_SOURCE").expect("DESKTOP_LIBC_SOURCE names the libc crate's source"),
    );
    println!("cargo:rerun-if-changed={}", libc.join("src").display());

    let mut cfg = ctest::TestGenerator::new();
    cfg.skip_private(true);
    // The C library's extensions, which the SDK's own builds see too.
    cfg.define("_GNU_SOURCE", None);
    cfg.flag("-ferror-limit=0");
    for header in HEADERS {
        cfg.header(header);
    }

    // Anonymous unions and structures have no C name to check against, and DIR and FILE are opaque
    // in the crate, as on every platform.
    cfg.skip_union(|union_| union_.ident().starts_with("__c_anonymous_"));
    cfg.skip_struct(|struct_| {
        struct_.ident().starts_with("__c_anonymous_") || matches!(struct_.ident(), "DIR" | "FILE")
    });
    cfg.skip_alias(|alias| {
        alias.ident().starts_with("__c_anonymous_") || alias.ident() == "__uint128"
    });

    // The crate's name for a signal handler; the C library's is its own.
    cfg.rename_type(|ty| (ty == "sighandler_t").then(|| "__sighandler".to_string()));

    // Typedefs are named as they are in C; everything else is a struct or union tag.
    cfg.rename_struct_ty(|ty| match ty {
        "sigval" => Some("union sigval".to_string()),
        "Dl_info" | "DIR" | "Elf64_Phdr" | "FILE" | "fd_set" => Some(ty.to_string()),
        ty if ty.ends_with("_t") => Some(ty.to_string()),
        _ => None,
    });
    cfg.rename_union_ty(|ty| ty.ends_with("_t").then(|| ty.to_string()));

    // The C library keeps the times in struct timespec members; the crate flattens them, as it does
    // for Linux. epoll_event's data is a union in C, which the crate gives as its u64.
    cfg.rename_struct_field(|struct_, field| match (struct_.ident(), field.ident()) {
        ("stat", "st_atime") => Some("st_atim.tv_sec".to_string()),
        ("stat", "st_mtime") => Some("st_mtim.tv_sec".to_string()),
        ("stat", "st_ctime") => Some("st_ctim.tv_sec".to_string()),
        ("stat", "st_atime_nsec") => Some("st_atim.tv_nsec".to_string()),
        ("stat", "st_mtime_nsec") => Some("st_mtim.tv_nsec".to_string()),
        ("stat", "st_ctime_nsec") => Some("st_ctim.tv_nsec".to_string()),
        ("epoll_event", "u64") => Some("data.u64".to_string()),
        _ => None,
    });

    // The crate gives a handler as an integer, which C's union of two function pointers is not.
    cfg.skip_struct_field_type(|struct_, field| {
        struct_.ident() == "sigaction" && field.ident() == "sa_sigaction"
    });

    // siginfo_t's padding stands for C's union, which has no single member to compare it with.
    cfg.skip_struct_field(|struct_, field| {
        struct_.ident() == "siginfo_t" && field.ident() == "_pad"
    });

    cfg.skip_fn(|function| ABSENT_FUNCTIONS.contains(&function.ident()));
    // With _GNU_SOURCE the headers name the GNU strerror_r, which the C library calls
    // __gnu_strerror_r. The crate binds the POSIX one, the symbol strerror_r, as std expects.
    cfg.skip_fn_ptrcheck(|function| function == "strerror_r");
    cfg.skip_const(|constant| ABSENT_CONSTANTS.contains(&constant.ident()));

    ctest::generate_test(&mut cfg, libc.join("src/lib.rs"), "ctest_output.rs").unwrap();
}
