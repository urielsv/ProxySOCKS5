package hostinfo

import "syscall"

// RaiseNofile sets the soft RLIMIT_NOFILE to the hard limit.
// soft and hard are the limits after the call.
func RaiseNofile() (soft, hard uint64, err error) {
	var lim syscall.Rlimit
	if err = syscall.Getrlimit(syscall.RLIMIT_NOFILE, &lim); err != nil {
		return 0, 0, err
	}
	lim.Cur = lim.Max
	if err = syscall.Setrlimit(syscall.RLIMIT_NOFILE, &lim); err != nil {
		return 0, lim.Max, err
	}
	if err = syscall.Getrlimit(syscall.RLIMIT_NOFILE, &lim); err != nil {
		return 0, 0, err
	}
	return lim.Cur, lim.Max, nil
}
