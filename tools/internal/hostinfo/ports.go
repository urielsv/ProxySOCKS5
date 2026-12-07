package hostinfo

import (
	"fmt"
	"os"
	"os/exec"
	"strconv"
	"strings"
)

// EphemeralPorts is the local port range, from /proc on Linux and sysctl on macOS.
func EphemeralPorts() (lo, hi int, ok bool) {
	if b, err := os.ReadFile("/proc/sys/net/ipv4/ip_local_port_range"); err == nil {
		var a, c int
		if _, err := fmt.Sscanf(string(b), "%d %d", &a, &c); err == nil && c >= a && a > 0 {
			return a, c, true
		}
	}
	first, err1 := sysctlInt("net.inet.ip.portrange.first")
	last, err2 := sysctlInt("net.inet.ip.portrange.last")
	if err1 != nil || err2 != nil || last < first || first <= 0 {
		return 0, 0, false
	}
	return first, last, true
}

func sysctlInt(name string) (int, error) {
	out, err := exec.Command("sysctl", "-n", name).Output()
	if err != nil {
		return 0, err
	}
	return strconv.Atoi(strings.TrimSpace(string(out)))
}
