//go:build !windows

package main

import "errors"

func RunService(string) error { return errors.New("--service requires Windows SCM") }
