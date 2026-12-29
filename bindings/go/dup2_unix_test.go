//go:build !linux && !windows

package crux_test

import "syscall"

func dup2FD(oldfd, newfd int) error {
	return syscall.Dup2(oldfd, newfd)
}
