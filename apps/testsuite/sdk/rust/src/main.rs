// *********************************************************
// *   Desktop Operating System
// *   Copyright (C) Andrew Harper
// *   SPDX-License-Identifier: MIT
// *
// *   Rust SDK fixture
// *********************************************************

//! A program cargo builds for the DesktopOS target and links with the SDK's desktop-cc, as a port
//! written in Rust is built, depending on crates.io's libc crate, which the SDK's desktop-cargo
//! patches to its own copy. It checks the parts of `std` every port leans on: arguments and the
//! environment, files and directories, threads with their locals and names, locks and channels,
//! unwinding, clocks, and starting a process, which is itself run again as `RustFixture child`.
//!
//! Each check prints a line; a failure names what was wrong. It exits 0 only if every check
//! passed, and prints `RustFixture: all checks passed` last.

use std::cell::Cell;
use std::fs;
use std::io::{Read, Write};
use std::os::unix::fs::{MetadataExt, PermissionsExt};
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode, Stdio};
use std::sync::{Arc, Condvar, Mutex, mpsc};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

type Check = Result<String, String>;

fn arguments() -> Check {
    let arguments: Vec<String> = std::env::args().collect();
    if arguments.get(1).map(String::as_str) != Some("given") {
        return Err(format!(
            "expected `given` as the first argument, got {arguments:?}"
        ));
    }
    let program = std::env::current_exe().map_err(|e| format!("current_exe: {e}"))?;
    if !program.ends_with("RustFixture") {
        return Err(format!("current_exe is {}", program.display()));
    }
    Ok(format!(
        "argv {arguments:?}, current_exe {}",
        program.display()
    ))
}

fn environment() -> Check {
    // SAFETY: the program has one thread when this runs.
    unsafe { std::env::set_var("RUST_FIXTURE", "value") };
    match std::env::var("RUST_FIXTURE") {
        Ok(value) if value == "value" => {}
        other => return Err(format!("set_var then var gave {other:?}")),
    }
    let count = std::env::vars().count();

    // The C library through the libc crate, crates.io's name for the SDK's copy.
    let pid = unsafe { libc::getpid() };
    if pid as u32 != std::process::id() {
        return Err(format!(
            "libc::getpid gave {pid}, std {}",
            std::process::id()
        ));
    }
    Ok(format!(
        "{count} variables, pid {pid} by libc, cwd {}",
        std::env::current_dir()
            .map_err(|e| e.to_string())?
            .display()
    ))
}

fn files(directory: &Path) -> Check {
    let _ = fs::remove_dir_all(directory);
    fs::create_dir_all(directory.join("nested")).map_err(|e| format!("create_dir_all: {e}"))?;

    let file = directory.join("file.txt");
    let mut writer = fs::File::create(&file).map_err(|e| format!("create: {e}"))?;
    writer
        .write_all(b"written by Rust\n")
        .map_err(|e| format!("write: {e}"))?;
    writer.sync_all().map_err(|e| format!("sync_all: {e}"))?;
    drop(writer);

    let mut text = String::new();
    fs::File::open(&file)
        .and_then(|mut reader| reader.read_to_string(&mut text))
        .map_err(|e| format!("read: {e}"))?;
    if text != "written by Rust\n" {
        return Err(format!("read back {text:?}"));
    }

    let metadata = fs::metadata(&file).map_err(|e| format!("metadata: {e}"))?;
    if metadata.len() != 16 || !metadata.is_file() || metadata.size() != 16 {
        return Err(format!(
            "metadata says {} bytes, file {}",
            metadata.len(),
            metadata.is_file()
        ));
    }
    let modified = metadata.modified().map_err(|e| format!("modified: {e}"))?;
    if modified.duration_since(UNIX_EPOCH).is_err() {
        return Err("modified before the epoch".into());
    }

    let mut permissions = metadata.permissions();
    permissions.set_mode(0o600);
    fs::set_permissions(&file, permissions).map_err(|e| format!("set_permissions: {e}"))?;

    let link = directory.join("link");
    std::os::unix::fs::symlink("file.txt", &link).map_err(|e| format!("symlink: {e}"))?;
    let target = fs::read_link(&link).map_err(|e| format!("read_link: {e}"))?;
    if target != Path::new("file.txt") {
        return Err(format!("read_link gave {}", target.display()));
    }
    if !fs::symlink_metadata(&link)
        .map_err(|e| format!("symlink_metadata: {e}"))?
        .is_symlink()
    {
        return Err("symlink_metadata did not see a link".into());
    }

    let renamed = directory.join("nested").join("renamed.txt");
    fs::rename(&file, &renamed).map_err(|e| format!("rename: {e}"))?;

    let mut names: Vec<String> = fs::read_dir(directory)
        .map_err(|e| format!("read_dir: {e}"))?
        .map(|entry| entry.map(|entry| entry.file_name().to_string_lossy().into_owned()))
        .collect::<Result<_, _>>()
        .map_err(|e| format!("read_dir entry: {e}"))?;
    names.sort();
    if names != ["link", "nested"] {
        return Err(format!("read_dir listed {names:?}"));
    }

    fs::remove_dir_all(directory).map_err(|e| format!("remove_dir_all: {e}"))?;
    if directory.exists() {
        return Err("the directory is still there".into());
    }
    Ok(format!(
        "wrote, read, linked, renamed, listed and removed under {}",
        directory.display()
    ))
}

thread_local! {
    static LOCAL: Cell<u32> = const { Cell::new(0) };
}

fn threads() -> Check {
    let total = Arc::new(Mutex::new(0u64));
    let (sender, receiver) = mpsc::channel();
    let handles: Vec<_> = (1..=8u32)
        .map(|index| {
            let total = Arc::clone(&total);
            let sender = sender.clone();
            std::thread::spawn(move || {
                LOCAL.with(|local| local.set(index));
                for _ in 0..1000 {
                    *total.lock().unwrap() += 1;
                }
                sender.send(LOCAL.with(Cell::get)).unwrap();
            })
        })
        .collect();
    drop(sender);
    for handle in handles {
        handle.join().map_err(|_| "a thread panicked".to_string())?;
    }
    let mut seen: Vec<u32> = receiver.iter().collect();
    seen.sort();
    if seen != (1..=8).collect::<Vec<_>>() || *total.lock().unwrap() != 8000 {
        return Err(format!(
            "threads saw locals {seen:?} and counted {}",
            total.lock().unwrap()
        ));
    }
    if LOCAL.with(Cell::get) != 0 {
        return Err("the main thread's local changed".into());
    }

    // A condition variable, waited on with a timeout and then signalled.
    let pair = Arc::new((Mutex::new(false), Condvar::new()));
    let signaller = Arc::clone(&pair);
    let waker = std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(20));
        *signaller.0.lock().unwrap() = true;
        signaller.1.notify_one();
    });
    let (lock, condition) = &*pair;
    let (ready, _) = condition
        .wait_timeout_while(lock.lock().unwrap(), Duration::from_secs(10), |ready| {
            !*ready
        })
        .unwrap();
    if !*ready {
        return Err("the condition variable timed out".into());
    }
    drop(ready);
    waker.join().unwrap();

    let sum: u64 = std::thread::scope(|scope| {
        let halves: Vec<_> = [0u64..500, 500..1000]
            .into_iter()
            .map(|range| scope.spawn(move || range.sum::<u64>()))
            .collect();
        halves.into_iter().map(|half| half.join().unwrap()).sum()
    });
    if sum != 499500 {
        return Err(format!("scoped threads summed {sum}"));
    }

    // Builder::name names the thread in the kernel, where pthread_getname_np reads it back. A
    // name longer than the C library's 63 bytes is cut to them.
    for name in ["rust-fixture-worker", &"n".repeat(70)] {
        let seen = std::thread::Builder::new()
            .name(name.to_string())
            .spawn(|| {
                let mut buffer = [0 as libc::c_char; 64];
                // SAFETY: the buffer is as long as the length passed.
                let result = unsafe {
                    libc::pthread_getname_np(libc::pthread_self(), buffer.as_mut_ptr(), buffer.len())
                };
                // SAFETY: on success the C library wrote a terminated string into the buffer.
                let seen = unsafe { std::ffi::CStr::from_ptr(buffer.as_ptr()) };
                (result, seen.to_string_lossy().into_owned())
            })
            .unwrap()
            .join()
            .unwrap();
        let expected = &name[..name.len().min(63)];
        if seen != (0, expected.to_string()) {
            return Err(format!("a thread named {name:?} read back {seen:?}"));
        }
    }

    let parallelism =
        std::thread::available_parallelism().map_err(|e| format!("available_parallelism: {e}"))?;
    Ok(format!(
        "8 threads, locals, a condvar, scoped threads, names; available parallelism {parallelism}"
    ))
}

fn unwinding() -> Check {
    std::panic::set_hook(Box::new(|_| {}));
    let caught = std::panic::catch_unwind(|| {
        let _guard = vec![1, 2, 3];
        panic!("deliberate");
    });
    let _ = std::panic::take_hook();
    match caught {
        Err(payload) if payload.downcast_ref::<&str>() == Some(&"deliberate") => {}
        Err(_) => return Err("caught a panic with the wrong payload".into()),
        Ok(()) => return Err("the panic was not caught".into()),
    }
    let joined = std::thread::spawn(|| -> () { std::panic::panic_any(7u8) }).join();
    match joined {
        Err(payload) if payload.downcast_ref::<u8>() == Some(&7) => {}
        _ => return Err("a thread's panic did not reach join".into()),
    }
    Ok("caught a panic, and one from another thread".into())
}

fn clocks() -> Check {
    let start = Instant::now();
    std::thread::sleep(Duration::from_millis(10));
    let elapsed = start.elapsed();
    if elapsed < Duration::from_millis(10) || elapsed > Duration::from_secs(10) {
        return Err(format!("slept 10 ms and measured {elapsed:?}"));
    }
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map_err(|e| e.to_string())?;
    // 2020-01-01: a clock earlier than that is not set.
    if now.as_secs() < 1_577_836_800 {
        return Err(format!(
            "the system time is {} s after the epoch",
            now.as_secs()
        ));
    }
    Ok(format!(
        "slept {elapsed:?}; {} s since the epoch",
        now.as_secs()
    ))
}

fn processes(program: &Path) -> Check {
    let output = Command::new(program)
        .arg("child")
        .env("RUST_FIXTURE_CHILD", "from the parent")
        .stdin(Stdio::null())
        .output()
        .map_err(|e| format!("spawn: {e}"))?;
    let text = String::from_utf8_lossy(&output.stdout);
    if output.status.code() != Some(3) || text != "child sees from the parent\n" {
        return Err(format!(
            "the child exited {:?} and printed {text:?}",
            output.status
        ));
    }

    let missing = Command::new("/nonexistent/program").status();
    if !matches!(&missing, Err(e) if e.kind() == std::io::ErrorKind::NotFound) {
        return Err(format!("spawning a missing program gave {missing:?}"));
    }
    Ok(format!(
        "a child ran, read its environment and exited {:?}",
        output.status.code()
    ))
}

fn child() -> ExitCode {
    let value = std::env::var("RUST_FIXTURE_CHILD").unwrap_or_default();
    println!("child sees {value}");
    ExitCode::from(3)
}

fn main() -> ExitCode {
    if std::env::args().nth(1).as_deref() == Some("child") {
        return child();
    }

    let program = std::env::current_exe().unwrap_or_else(|_| PathBuf::from("RustFixture"));
    let scratch = std::env::temp_dir().join(format!("RustFixture-{}", std::process::id()));
    let checks: [(&str, Box<dyn Fn() -> Check>); 7] = [
        ("arguments", Box::new(arguments)),
        ("environment", Box::new(environment)),
        ("files", Box::new(move || files(&scratch))),
        ("threads", Box::new(threads)),
        ("unwinding", Box::new(unwinding)),
        ("clocks", Box::new(clocks)),
        ("processes", Box::new(move || processes(&program))),
    ];

    let mut failed = 0;
    for (name, check) in &checks {
        match check() {
            Ok(detail) => println!("RustFixture: {name}: {detail}"),
            Err(problem) => {
                println!("RustFixture: {name} FAILED: {problem}");
                failed += 1;
            }
        }
    }
    if failed > 0 {
        println!("RustFixture: {failed} check(s) failed");
        return ExitCode::FAILURE;
    }
    println!("RustFixture: all checks passed");
    ExitCode::SUCCESS
}
