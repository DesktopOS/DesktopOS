// *********************************************************
// *   Desktop Operating System
// *   Copyright (C) Andrew Harper
// *   SPDX-License-Identifier: MIT
// *
// *   golang.org/x/sys check
// *********************************************************

// XSysTest checks the SDK's golang.org/x/sys/unix on DesktopOS. What
// tools/build-x-sys-test.py generates from the package compares every
// constant with the SDK's headers, every type's size, alignment and fields
// with the C type it was generated from, and every function the package
// binds with what libbase.so exports (generated.go, written beside this file
// when it is built). The checks here call the package: files, directories,
// pipes, polling, memory, processes, sockets, clocks and randomness.
//
// It prints each difference or failure, exits non-zero if there were any, and
// prints "XSysTest: all checks passed" last otherwise.
package main

import (
	"bytes"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"time"
	"unsafe"

	"golang.org/x/sys/unix"
)

var failures int

func fail(format string, arguments ...any) {
	fmt.Printf("XSysTest: "+format+"\n", arguments...)
	failures++
}

type layout struct {
	size, align uintptr
	fields      []field
}

type field struct {
	name         string
	offset, size uintptr
}

// compareLayouts reports where a type of the package and the C type it was
// generated from differ: in size, in alignment unless the type is known to
// differ, or in a named field of the Go type that has no field of the C type
// at its offset with its size. The C type's own padding has no Go name.
func compareLayouts(name string, goType, cType layout, alignmentDiffers bool) {
	if goType.size != cType.size {
		fail("%s is %d bytes, and the C type %d", name, goType.size, cType.size)
		return
	}
	if goType.align != cType.align && !alignmentDiffers {
		fail("%s is aligned to %d bytes, and the C type to %d", name, goType.align, cType.align)
	}
	for _, f := range goType.fields {
		if f.name == "_" {
			continue
		}
		found := false
		for _, c := range cType.fields {
			if c.offset == f.offset && c.size == f.size {
				found = true
				break
			}
		}
		if !found {
			fail("%s.%s, %d bytes at %d, is no field of the C type", name, f.name, f.size, f.offset)
		}
	}
}

func files() error {
	directory, err := os.MkdirTemp("", "xsystest")
	if err != nil {
		return err
	}
	defer os.RemoveAll(directory)

	path := filepath.Join(directory, "file")
	fd, err := unix.Open(path, unix.O_CREAT|unix.O_WRONLY|unix.O_CLOEXEC, 0o644)
	if err != nil {
		return fmt.Errorf("Open: %v", err)
	}
	if n, err := unix.Write(fd, []byte("written")); n != 7 || err != nil {
		return fmt.Errorf("Write gave %d, %v", n, err)
	}
	var stat unix.Stat_t
	if err := unix.Fstat(fd, &stat); err != nil || stat.Size != 7 || stat.Mode&unix.S_IFMT != unix.S_IFREG {
		return fmt.Errorf("Fstat gave size %d and mode %o, %v", stat.Size, stat.Mode, err)
	}
	flags, err := unix.FcntlInt(uintptr(fd), unix.F_GETFL, 0)
	if err != nil || flags&unix.O_ACCMODE != unix.O_WRONLY {
		return fmt.Errorf("F_GETFL gave %#x, %v", flags, err)
	}
	if err := unix.Close(fd); err != nil {
		return fmt.Errorf("Close: %v", err)
	}
	if err := unix.Symlink("file", filepath.Join(directory, "link")); err != nil {
		return fmt.Errorf("Symlink: %v", err)
	}
	if err := unix.Lstat(filepath.Join(directory, "link"), &stat); err != nil || stat.Mode&unix.S_IFMT != unix.S_IFLNK {
		return fmt.Errorf("Lstat of a link gave mode %o, %v", stat.Mode, err)
	}
	if err := unix.Stat(filepath.Join(directory, "link"), &stat); err != nil || stat.Size != 7 {
		return fmt.Errorf("Stat through a link gave size %d, %v", stat.Size, err)
	}

	// The directory's entries, through Getdents.
	dfd, err := unix.Open(directory, unix.O_RDONLY|unix.O_DIRECTORY, 0)
	if err != nil {
		return fmt.Errorf("Open of a directory: %v", err)
	}
	defer unix.Close(dfd)
	// At an odd address, which Linux's getdents64 accepts and byte slices can have.
	storage := make([]byte, 4097)
	start := 1 - int(uintptr(unsafe.Pointer(&storage[0]))%2)
	buffer := storage[start : start+4096]
	n, err := unix.ReadDirent(dfd, buffer)
	if err != nil {
		return fmt.Errorf("ReadDirent: %v", err)
	}
	_, _, names := unix.ParseDirent(buffer[:n], -1, nil)
	found := map[string]bool{}
	for _, name := range names {
		found[name] = true
	}
	if !found["file"] || !found["link"] {
		return fmt.Errorf("ReadDirent listed %v", names)
	}

	if err := unix.Access(filepath.Join(directory, "missing"), unix.F_OK); err != unix.ENOENT {
		return fmt.Errorf("Access of a missing file gave %v", err)
	}
	working, err := unix.Getwd()
	if expected, _ := os.Getwd(); err != nil || working != expected {
		return fmt.Errorf("Getwd gave %q, %v", working, err)
	}
	return nil
}

func pipes() error {
	var p [2]int
	if err := unix.Pipe2(p[:], unix.O_CLOEXEC); err != nil {
		return fmt.Errorf("Pipe2: %v", err)
	}
	defer unix.Close(p[0])
	defer unix.Close(p[1])

	fds := []unix.PollFd{{Fd: int32(p[0]), Events: unix.POLLIN}}
	if n, err := unix.Poll(fds, 0); n != 0 || err != nil {
		return fmt.Errorf("Poll of an empty pipe gave %d, %v", n, err)
	}
	if _, err := unix.Write(p[1], []byte("through")); err != nil {
		return fmt.Errorf("Write: %v", err)
	}
	if n, err := unix.Poll(fds, 1000); n != 1 || err != nil || fds[0].Revents&unix.POLLIN == 0 {
		return fmt.Errorf("Poll of a pipe with bytes gave %d, events %#x, %v", n, fds[0].Revents, err)
	}
	var readable unix.FdSet
	readable.Set(p[0])
	timeout := unix.NsecToTimeval(int64(time.Second))
	if n, err := unix.Select(p[0]+1, &readable, nil, nil, &timeout); n != 1 || err != nil || !readable.IsSet(p[0]) {
		return fmt.Errorf("Select gave %d, %v", n, err)
	}
	buffer := make([]byte, 16)
	if n, err := unix.Read(p[0], buffer); err != nil || string(buffer[:n]) != "through" {
		return fmt.Errorf("Read gave %q, %v", buffer[:n], err)
	}
	if _, err := unix.IoctlGetTermios(p[0], unix.TCGETS); err != unix.ENOTTY {
		return fmt.Errorf("TCGETS on a pipe gave %v", err)
	}
	return nil
}

func memory() error {
	page := unix.Getpagesize()
	region, err := unix.Mmap(-1, 0, 2*page, unix.PROT_READ|unix.PROT_WRITE, unix.MAP_ANON|unix.MAP_PRIVATE)
	if err != nil {
		return fmt.Errorf("Mmap: %v", err)
	}
	copy(region[page:], "mapped")
	if err := unix.Mprotect(region[:page], unix.PROT_READ); err != nil {
		return fmt.Errorf("Mprotect: %v", err)
	}
	if !bytes.HasPrefix(region[page:], []byte("mapped")) {
		return errors.New("the mapping did not keep what was written")
	}
	return unix.Munmap(region)
}

func processes() error {
	if unix.Getpid() != os.Getpid() || unix.Getppid() != os.Getppid() {
		return fmt.Errorf("Getpid gave %d and os %d", unix.Getpid(), os.Getpid())
	}
	if err := unix.Kill(unix.Getpid(), 0); err != nil {
		return fmt.Errorf("Kill with no signal: %v", err)
	}
	var name unix.Utsname
	if err := unix.Uname(&name); err != nil || unix.ByteSliceToString(name.Sysname[:]) == "" {
		return fmt.Errorf("Uname gave %q, %v", name.Sysname[:], err)
	}
	var limit unix.Rlimit
	if err := unix.Getrlimit(unix.RLIMIT_NOFILE, &limit); err != nil || limit.Cur == 0 {
		return fmt.Errorf("Getrlimit gave %+v, %v", limit, err)
	}

	program, err := os.Executable()
	if err != nil {
		return err
	}
	child, err := os.StartProcess(program, []string{program, "exit"}, &os.ProcAttr{})
	if err != nil {
		return fmt.Errorf("starting a child: %v", err)
	}
	var status unix.WaitStatus
	var usage unix.Rusage
	if pid, err := unix.Wait4(child.Pid, &status, 0, &usage); pid != child.Pid || err != nil {
		return fmt.Errorf("Wait4 gave %d, %v", pid, err)
	}
	if !status.Exited() || status.ExitStatus() != 3 {
		return fmt.Errorf("a child that exited 3 had status %#x", uint32(status))
	}
	return nil
}

func sockets() error {
	s, err := unix.Socket(unix.AF_INET, unix.SOCK_STREAM|unix.SOCK_CLOEXEC, 0)
	if err != nil {
		return fmt.Errorf("Socket: %v", err)
	}
	defer unix.Close(s)
	if err := unix.SetsockoptInt(s, unix.SOL_SOCKET, unix.SO_REUSEADDR, 1); err != nil {
		return fmt.Errorf("SetsockoptInt: %v", err)
	}
	if err := unix.Bind(s, &unix.SockaddrInet4{Addr: [4]byte{127, 0, 0, 1}}); err != nil {
		return fmt.Errorf("Bind: %v", err)
	}
	if err := unix.Listen(s, 1); err != nil {
		return fmt.Errorf("Listen: %v", err)
	}
	address, err := unix.Getsockname(s)
	if err != nil {
		return fmt.Errorf("Getsockname: %v", err)
	}
	inet, ok := address.(*unix.SockaddrInet4)
	if !ok || inet.Port == 0 || inet.Addr != [4]byte{127, 0, 0, 1} {
		return fmt.Errorf("Getsockname gave %#v", address)
	}

	pair, err := unix.Socketpair(unix.AF_UNIX, unix.SOCK_STREAM, 0)
	if err != nil {
		return fmt.Errorf("Socketpair: %v", err)
	}
	defer unix.Close(pair[0])
	defer unix.Close(pair[1])
	if err := unix.Sendto(pair[0], []byte("paired"), 0, nil); err != nil {
		return fmt.Errorf("Sendto: %v", err)
	}
	buffer := make([]byte, 16)
	if n, _, err := unix.Recvfrom(pair[1], buffer, 0); err != nil || string(buffer[:n]) != "paired" {
		return fmt.Errorf("Recvfrom gave %q, %v", buffer[:n], err)
	}
	return nil
}

func clocksAndRandomness() error {
	var before, after unix.Timespec
	if err := unix.ClockGettime(unix.CLOCK_MONOTONIC, &before); err != nil {
		return fmt.Errorf("ClockGettime: %v", err)
	}
	if err := unix.Nanosleep(&unix.Timespec{Nsec: 2000000}, nil); err != nil {
		return fmt.Errorf("Nanosleep: %v", err)
	}
	if err := unix.ClockGettime(unix.CLOCK_MONOTONIC, &after); err != nil || after.Nano()-before.Nano() < 2000000 {
		return fmt.Errorf("a 2 ms sleep took %d ns, %v", after.Nano()-before.Nano(), err)
	}
	random := make([]byte, 300)
	if n, err := unix.Getrandom(random, 0); n != len(random) || err != nil || bytes.Count(random, []byte{0}) > 30 {
		return fmt.Errorf("Getrandom gave %d bytes, %v", n, err)
	}
	return nil
}

func main() {
	if len(os.Args) == 2 && os.Args[1] == "exit" {
		os.Exit(3)
	}

	constants, types, functions := checkGenerated()
	fmt.Printf("XSysTest: %d constants, %d types and %d functions checked\n", constants, types, functions)

	for _, check := range []struct {
		name string
		run  func() error
	}{
		{"files", files},
		{"pipes", pipes},
		{"memory", memory},
		{"processes", processes},
		{"sockets", sockets},
		{"clocks and randomness", clocksAndRandomness},
	} {
		if err := check.run(); err != nil {
			fail("%s: %v", check.name, err)
		}
	}

	if failures != 0 {
		fmt.Printf("XSysTest: %d failure(s)\n", failures)
		os.Exit(1)
	}
	fmt.Println("XSysTest: all checks passed")
}
