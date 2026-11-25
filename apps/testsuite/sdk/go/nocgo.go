// *********************************************************
// *   Desktop Operating System
// *   Copyright (C) Andrew Harper
// *   SPDX-License-Identifier: MIT
// *
// *   Go SDK fixture
// *********************************************************

//go:build !cgo

package main

func cgoCalls() (string, error) {
	return "built without cgo", nil
}
