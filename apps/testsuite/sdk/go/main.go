// *********************************************************
// *   Desktop Operating System
// *   Copyright (C) Andrew Harper
// *   SPDX-License-Identifier: MIT
// *
// *   Go SDK fixture
// *********************************************************

// GoFixture is a program the SDK's desktop-go builds for DesktopOS and its
// desktop-cc links, as a port written in Go is built. It checks what every Go
// program leans on: arguments and the environment, goroutines on several
// threads with channels and locks, timers, the collector, a nil dereference
// recovered as a panic, a loop without calls preempted, a thread ending with
// the goroutine locked to it, files and directories, starting itself as a
// child, signals, TCP over loopback, a time zone and the system's
// certificates. Built with cgo, as desktop-go builds by default, it also calls
// C and is called from C (cgo.go); the suite runs a build without cgo too,
// GoFixtureNoCgo, since the runtime starts its threads differently then.
//
// Each check prints a line; a failure names what was wrong. It exits 0 only if
// every check passed, and prints "GoFixture: all checks passed" last. Run as
// "GoFixture child <what>", it is the child the process checks start.
package main

import (
	"bufio"
	"crypto/x509"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"os/signal"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
)

type check struct {
	name string
	run  func() (string, error)
}

func arguments() (string, error) {
	if len(os.Args) < 2 || os.Args[1] != "given" {
		return "", fmt.Errorf("expected `given` as the first argument, got %q", os.Args)
	}
	program, err := os.Executable()
	if err != nil {
		return "", fmt.Errorf("os.Executable: %v", err)
	}
	if name := filepath.Base(program); name != "GoFixture" && name != "GoFixtureNoCgo" {
		return "", fmt.Errorf("os.Executable is %s", program)
	}
	return fmt.Sprintf("%d arguments, run as %s", len(os.Args), program), nil
}

func environment() (string, error) {
	if err := os.Setenv("GOFIXTURE_VALUE", "set"); err != nil {
		return "", err
	}
	if got := os.Getenv("GOFIXTURE_VALUE"); got != "set" {
		return "", fmt.Errorf("Getenv after Setenv gave %q", got)
	}
	return fmt.Sprintf("%d variables", len(os.Environ())), nil
}

// goroutines runs more goroutines than processors through channels and a
// mutex, with GOMAXPROCS above one so the scheduler starts threads.
func goroutines() (string, error) {
	previous := runtime.GOMAXPROCS(4)
	defer runtime.GOMAXPROCS(previous)

	const workers, rounds = 32, 1000
	var mutex sync.Mutex
	total := 0
	results := make(chan int, workers)
	var wait sync.WaitGroup
	for w := 0; w < workers; w++ {
		wait.Add(1)
		go func() {
			defer wait.Done()
			sum := 0
			for i := 0; i < rounds; i++ {
				mutex.Lock()
				total++
				mutex.Unlock()
				sum += i
			}
			results <- sum
		}()
	}
	wait.Wait()
	close(results)
	sums := 0
	for s := range results {
		sums += s
	}
	if total != workers*rounds || sums != workers*rounds*(rounds-1)/2 {
		return "", fmt.Errorf("counted %d and summed %d", total, sums)
	}
	return fmt.Sprintf("%d goroutines on %d processors", workers, runtime.NumCPU()), nil
}

func timers() (string, error) {
	start := time.Now()
	time.Sleep(20 * time.Millisecond)
	slept := time.Since(start)
	if slept < 20*time.Millisecond {
		return "", fmt.Errorf("a 20 ms sleep took %v", slept)
	}

	ticks := 0
	ticker := time.NewTicker(5 * time.Millisecond)
	timeout := time.After(time.Second)
	for ticks < 3 {
		select {
		case <-ticker.C:
			ticks++
		case <-timeout:
			ticker.Stop()
			return "", fmt.Errorf("%d ticks of 5 ms in a second", ticks)
		}
	}
	ticker.Stop()
	if time.Now().Year() < 2026 {
		return "", fmt.Errorf("the wall clock says %v", time.Now())
	}
	return fmt.Sprintf("slept %v", slept.Round(time.Millisecond)), nil
}

// collection allocates far more than it keeps, so the collector has to run,
// and checks finalizers ran for what it freed.
func collection() (string, error) {
	var freed atomic.Int32
	for i := 0; i < 64; i++ {
		block := new([1 << 16]byte)
		runtime.SetFinalizer(block, func(*[1 << 16]byte) { freed.Add(1) })
	}
	kept := make([][]byte, 0, 16)
	for i := 0; i < 4096; i++ {
		block := make([]byte, 64<<10)
		block[0] = byte(i)
		if i%256 == 0 {
			kept = append(kept, block)
		}
	}
	for i := 0; i < 5 && freed.Load() == 0; i++ {
		runtime.GC()
		time.Sleep(10 * time.Millisecond)
	}
	var stats runtime.MemStats
	runtime.ReadMemStats(&stats)
	if stats.NumGC == 0 {
		return "", errors.New("the collector never ran")
	}
	if freed.Load() == 0 {
		return "", errors.New("no finalizer ran")
	}
	for i, block := range kept {
		if block[0] != byte(i*256) {
			return "", fmt.Errorf("kept block %d holds %d", i, block[0])
		}
	}
	return fmt.Sprintf("%d collections, %d finalizers", stats.NumGC, freed.Load()), nil
}

type node struct{ next *node }

// nilDereference reads through a nil pointer, which faults; the runtime turns
// the fault into a panic that recover catches.
func nilDereference() (message string, err error) {
	defer func() {
		r := recover()
		if r == nil {
			err = errors.New("no panic")
			return
		}
		runtimeError, ok := r.(runtime.Error)
		if !ok || !strings.Contains(runtimeError.Error(), "nil pointer dereference") {
			err = fmt.Errorf("recovered %v", r)
			return
		}
		message = runtimeError.Error()
	}()
	var list *node
	return fmt.Sprint(list.next), nil
}

func files() (string, error) {
	directory, err := os.MkdirTemp("", "gofixture")
	if err != nil {
		return "", fmt.Errorf("MkdirTemp: %v", err)
	}
	defer os.RemoveAll(directory)

	path := filepath.Join(directory, "file.txt")
	if err := os.WriteFile(path, []byte("written by Go\n"), 0o644); err != nil {
		return "", fmt.Errorf("WriteFile: %v", err)
	}
	contents, err := os.ReadFile(path)
	if err != nil || string(contents) != "written by Go\n" {
		return "", fmt.Errorf("ReadFile gave %q, %v", contents, err)
	}
	info, err := os.Stat(path)
	if err != nil || info.Size() != int64(len(contents)) || !info.Mode().IsRegular() {
		return "", fmt.Errorf("Stat gave %v, %v", info, err)
	}
	if err := os.Mkdir(filepath.Join(directory, "inner"), 0o755); err != nil {
		return "", fmt.Errorf("Mkdir: %v", err)
	}
	if err := os.Rename(path, filepath.Join(directory, "inner", "moved.txt")); err != nil {
		return "", fmt.Errorf("Rename: %v", err)
	}
	if err := os.Symlink("inner/moved.txt", filepath.Join(directory, "link")); err != nil {
		return "", fmt.Errorf("Symlink: %v", err)
	}
	target, err := os.Readlink(filepath.Join(directory, "link"))
	if err != nil || target != "inner/moved.txt" {
		return "", fmt.Errorf("Readlink gave %q, %v", target, err)
	}
	entries, err := os.ReadDir(directory)
	if err != nil {
		return "", fmt.Errorf("ReadDir: %v", err)
	}
	var names []string
	for _, entry := range entries {
		names = append(names, entry.Name())
	}
	if strings.Join(names, ",") != "inner,link" {
		return "", fmt.Errorf("ReadDir listed %v", names)
	}
	if _, err := os.Stat(filepath.Join(directory, "missing")); !errors.Is(err, os.ErrNotExist) {
		return "", fmt.Errorf("Stat of a missing file gave %v", err)
	}
	working, err := os.Getwd()
	if err != nil || !filepath.IsAbs(working) {
		return "", fmt.Errorf("Getwd gave %q, %v", working, err)
	}
	return fmt.Sprintf("in %s", directory), nil
}

// lockedThreads ends goroutines that locked their threads and never unlocked
// them, which ends the threads too.
func lockedThreads() (string, error) {
	const count = 4
	for i := 0; i < count; i++ {
		done := make(chan struct{})
		go func() {
			runtime.LockOSThread()
			close(done)
		}()
		<-done
	}
	// Each thread ends after its goroutine; a failure to end it ends the program.
	time.Sleep(50 * time.Millisecond)
	return fmt.Sprintf("%d goroutines ended locked to their threads", count), nil
}

// spin is a loop without function calls, so only asynchronous preemption can
// stop it: the collector has to stop it to finish.
//
//go:noinline
func spin(stop *atomic.Bool, counter *uint64) {
	for !stop.Load() {
		*counter++
	}
}

func preemption() (string, error) {
	previous := runtime.GOMAXPROCS(2)
	defer runtime.GOMAXPROCS(previous)

	var stop atomic.Bool
	var counter uint64
	go spin(&stop, &counter)
	time.Sleep(10 * time.Millisecond)

	collected := make(chan struct{})
	start := time.Now()
	go func() {
		runtime.GC()
		close(collected)
	}()
	select {
	case <-collected:
		stop.Store(true)
		return fmt.Sprintf("a collection stopped a loop without calls in %v", time.Since(start).Round(time.Millisecond)), nil
	case <-time.After(10 * time.Second):
		return "", errors.New("a collection waited 10 s for a loop without calls")
	}
}

func processes() (string, error) {
	program, err := os.Executable()
	if err != nil {
		return "", err
	}
	child := exec.Command(program, "child", "echo")
	child.Env = append(os.Environ(), "GOFIXTURE_CHILD=inherited")
	child.Stdin = strings.NewReader("to the child\n")
	output, err := child.Output()
	if err != nil {
		return "", fmt.Errorf("the child: %v", err)
	}
	if string(output) != "to the child\ninherited\n" {
		return "", fmt.Errorf("the child printed %q", output)
	}

	failing := exec.Command(program, "child", "exit")
	err = failing.Run()
	var exitError *exec.ExitError
	if !errors.As(err, &exitError) || exitError.ExitCode() != 3 {
		return "", fmt.Errorf("a child exiting 3 gave %v", err)
	}

	// A pipe from one child to another.
	reader, writer, err := os.Pipe()
	if err != nil {
		return "", fmt.Errorf("Pipe: %v", err)
	}
	producer := exec.Command(program, "child", "produce")
	producer.Stdout = writer
	if err := producer.Start(); err != nil {
		return "", fmt.Errorf("starting a child: %v", err)
	}
	writer.Close()
	lines := 0
	scanner := bufio.NewScanner(reader)
	for scanner.Scan() {
		lines++
	}
	reader.Close()
	if err := producer.Wait(); err != nil || lines != 1000 {
		return "", fmt.Errorf("read %d lines through a pipe, and the child gave %v", lines, err)
	}
	return "children ran, read their input and environment, and exited with their codes", nil
}

func signals() (string, error) {
	interrupts := make(chan os.Signal, 1)
	signal.Notify(interrupts, os.Interrupt)
	defer signal.Stop(interrupts)
	if err := syscall.Kill(os.Getpid(), syscall.SIGINT); err != nil {
		return "", fmt.Errorf("Kill: %v", err)
	}
	select {
	case got := <-interrupts:
		if got != os.Interrupt {
			return "", fmt.Errorf("received %v", got)
		}
	case <-time.After(5 * time.Second):
		return "", errors.New("an interrupt asked for never arrived")
	}

	// A child that never asked ends on one, however busy.
	program, err := os.Executable()
	if err != nil {
		return "", err
	}
	busy := exec.Command(program, "child", "busy")
	if err := busy.Start(); err != nil {
		return "", fmt.Errorf("starting a child: %v", err)
	}
	time.Sleep(50 * time.Millisecond)
	if err := busy.Process.Signal(os.Interrupt); err != nil {
		busy.Process.Kill()
		return "", fmt.Errorf("Signal: %v", err)
	}
	// Ended for good if the interrupt does not end it, which the status then says.
	backstop := time.AfterFunc(10*time.Second, func() { busy.Process.Kill() })
	err = busy.Wait()
	backstop.Stop()
	status, ok := busy.ProcessState.Sys().(syscall.WaitStatus)
	if !ok || !status.Signaled() || status.Signal() != syscall.SIGINT {
		return "", fmt.Errorf("a busy child interrupted gave %v", err)
	}
	return "an interrupt asked for arrived, and one not asked for ended a busy child", nil
}

func loopback() (string, error) {
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		return "", fmt.Errorf("Listen: %v", err)
	}
	defer listener.Close()
	served := make(chan error, 1)
	go func() {
		connection, err := listener.Accept()
		if err != nil {
			served <- err
			return
		}
		defer connection.Close()
		_, err = io.Copy(connection, connection)
		served <- err
	}()

	connection, err := net.DialTimeout("tcp", listener.Addr().String(), 5*time.Second)
	if err != nil {
		return "", fmt.Errorf("Dial: %v", err)
	}
	connection.SetDeadline(time.Now().Add(5 * time.Second))
	message := strings.Repeat("echoed over loopback ", 4096)
	go connection.Write([]byte(message))
	received := make([]byte, len(message))
	if _, err := io.ReadFull(connection, received); err != nil {
		return "", fmt.Errorf("reading the echo: %v", err)
	}
	connection.Close()
	if string(received) != message {
		return "", errors.New("the echo differs")
	}
	if err := <-served; err != nil {
		return "", fmt.Errorf("the server: %v", err)
	}
	return fmt.Sprintf("%d bytes echoed through %v", len(message), listener.Addr()), nil
}

// interfaces looks for loopback, which the network service always has, through both of net's listings.
func interfaces() (string, error) {
	all, err := net.Interfaces()
	if err != nil {
		return "", fmt.Errorf("Interfaces: %v", err)
	}
	for _, each := range all {
		if each.Flags&net.FlagLoopback == 0 {
			continue
		}
		if each.Flags&net.FlagUp == 0 || each.Index == 0 {
			return "", fmt.Errorf("loopback is %+v", each)
		}
		named, err := net.InterfaceByIndex(each.Index)
		if err != nil || named.Name != each.Name {
			return "", fmt.Errorf("InterfaceByIndex(%d) gave %v, %v", each.Index, named, err)
		}
		addresses, err := each.Addrs()
		if err != nil {
			return "", fmt.Errorf("Addrs: %v", err)
		}
		for _, address := range addresses {
			if address.String() == "127.0.0.1/8" {
				return fmt.Sprintf("%d interfaces, %s among them with %v", len(all), each.Name, address), nil
			}
		}
		return "", fmt.Errorf("%s has %v", each.Name, addresses)
	}
	return "", fmt.Errorf("no loopback among %v", all)
}

func zones() (string, error) {
	location, err := time.LoadLocation("America/New_York")
	if err != nil {
		return "", fmt.Errorf("LoadLocation: %v", err)
	}
	summer := time.Date(2026, 7, 1, 12, 0, 0, 0, location)
	if name, offset := summer.Zone(); name != "EDT" || offset != -4*60*60 {
		return "", fmt.Errorf("July in New York is %s %d", name, offset)
	}
	return fmt.Sprintf("New York is %s; the local zone is %s", summer.Format("MST -0700"), time.Local), nil
}

func certificates() (string, error) {
	pool, err := x509.SystemCertPool()
	if err != nil {
		return "", fmt.Errorf("SystemCertPool: %v", err)
	}
	if pool.Equal(x509.NewCertPool()) {
		return "", errors.New("the system's pool is empty")
	}
	return "the system's pool has certificates", nil
}

// runChild is the program as the process checks start it.
func runChild(what string) {
	switch what {
	case "echo":
		input, _ := io.ReadAll(os.Stdin)
		fmt.Printf("%s%s\n", input, os.Getenv("GOFIXTURE_CHILD"))
	case "exit":
		os.Exit(3)
	case "produce":
		for i := 0; i < 1000; i++ {
			fmt.Printf("line %d\n", i)
		}
	case "busy":
		var counter uint64
		var never atomic.Bool
		spin(&never, &counter)
	}
}

func main() {
	if len(os.Args) == 3 && os.Args[1] == "child" {
		runChild(os.Args[2])
		return
	}
	// For useTunnel, which has names only the C library's resolver can find.
	if len(os.Args) == 3 && os.Args[1] == "lookup" {
		addresses, err := net.LookupHost(os.Args[2])
		fmt.Println(addresses, err)
		if err != nil {
			os.Exit(1)
		}
		return
	}

	checks := []check{
		{"arguments", arguments},
		{"environment", environment},
		{"goroutines", goroutines},
		{"timers", timers},
		{"collection", collection},
		{"nil dereference", nilDereference},
		{"preemption", preemption},
		{"locked threads", lockedThreads},
		{"cgo", cgoCalls},
		{"files", files},
		{"processes", processes},
		{"signals", signals},
		{"loopback", loopback},
		{"interfaces", interfaces},
		{"zones", zones},
		{"certificates", certificates},
	}
	failed := 0
	for _, c := range checks {
		message, err := c.run()
		if err != nil {
			fmt.Printf("GoFixture: %s: FAILED: %v\n", c.name, err)
			failed++
			continue
		}
		fmt.Printf("GoFixture: %s: %s\n", c.name, message)
	}
	if failed != 0 {
		fmt.Printf("GoFixture: %d of %d checks failed\n", failed, len(checks))
		os.Exit(1)
	}
	fmt.Println("GoFixture: all checks passed")
}
