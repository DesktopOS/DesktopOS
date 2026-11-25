// *********************************************************
// *   Desktop Operating System
// *   Copyright (C) Andrew Harper
// *   SPDX-License-Identifier: MIT
// *
// *   Go SDK fixture
// *********************************************************

//go:build cgo

package main

/*
#include <stddef.h>
#include <stdlib.h>

int fixtureAdd(int a, int b);
void fixtureCallGo(int n);
int fixtureCallGoFromThreads(int count, int n);
size_t fixtureLength(const char *text);
int fixtureWaitForByte(int descriptor);
*/
import "C"

import (
	"errors"
	"fmt"
	"os"
	"runtime"
	"sync/atomic"
	"time"
	"unsafe"
)

var added atomic.Int64

//export fixtureAdded
func fixtureAdded(n C.int) {
	added.Add(int64(n))
}

// cgoCalls calls C, has C call back into Go on the calling thread and on
// threads the C library started, passes a string through C, and blocks in C
// with one processor, which another goroutine has to be given to wake it.
func cgoCalls() (string, error) {
	if sum := C.fixtureAdd(2, 3); sum != 5 {
		return "", fmt.Errorf("C added 2 and 3 and got %d", sum)
	}

	added.Store(0)
	C.fixtureCallGo(5)
	if got := added.Load(); got != 5 {
		return "", fmt.Errorf("a call back from C added %d, not 5", got)
	}
	const threads = 8
	if C.fixtureCallGoFromThreads(threads, 10) != 0 {
		return "", errors.New("C could not start or join its threads")
	}
	if got := added.Load(); got != 5+threads*10 {
		return "", fmt.Errorf("%d threads of C's calling Go added %d, not %d", threads, got-5, threads*10)
	}

	text := C.CString("passed through C")
	defer C.free(unsafe.Pointer(text))
	if length := C.fixtureLength(text); length != 16 || C.GoString(text) != "passed through C" {
		return "", fmt.Errorf("C measured %d bytes of %q", length, C.GoString(text))
	}

	reader, writer, err := os.Pipe()
	if err != nil {
		return "", fmt.Errorf("Pipe: %v", err)
	}
	defer reader.Close()
	defer writer.Close()
	descriptor := C.int(reader.Fd())
	previous := runtime.GOMAXPROCS(1)
	defer runtime.GOMAXPROCS(previous)
	waited := make(chan C.int, 1)
	go func() {
		waited <- C.fixtureWaitForByte(descriptor)
	}()
	time.Sleep(20 * time.Millisecond)
	if _, err := writer.Write([]byte{1}); err != nil {
		return "", fmt.Errorf("Write: %v", err)
	}
	if <-waited != 0 {
		return "", errors.New("a goroutine blocked in C kept the only processor")
	}
	return fmt.Sprintf("C called Go from %d threads of its own", threads), nil
}
