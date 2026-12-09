package main

import (
	"bufio"
	"fmt"
	"io"
	"net/netip"
	"strings"
	"time"
)

type zone map[string]zoneEntry

type zoneEntry struct {
	addresses []netip.Addr
	servfail  bool
	delay     time.Duration
}

func readZone(r io.Reader) (zone, error) {
	z := make(zone)
	scanner := bufio.NewScanner(r)
	line := 0
	for scanner.Scan() {
		line++
		text, _, _ := strings.Cut(scanner.Text(), "#")
		fields := strings.Fields(text)
		if len(fields) == 0 {
			continue
		}
		if err := z.add(fields); err != nil {
			return nil, fmt.Errorf("zone line %d: %w", line, err)
		}
	}
	if err := scanner.Err(); err != nil {
		return nil, fmt.Errorf("read zone: %w", err)
	}
	return z, nil
}

func (z zone) add(fields []string) error {
	name, ok := zoneName(fields[0])
	if !ok {
		return fmt.Errorf("invalid name %q", fields[0])
	}
	if len(fields) < 2 {
		return fmt.Errorf("missing record type")
	}
	entry := z[name]
	switch strings.ToLower(fields[1]) {
	case "a", "aaaa":
		if len(fields) != 3 {
			return fmt.Errorf("%s requires one address", fields[1])
		}
		address, err := netip.ParseAddr(fields[2])
		ipv4 := strings.EqualFold(fields[1], "A")
		if err != nil || address.Zone() != "" || address.Is4() != ipv4 {
			return fmt.Errorf("invalid %s address %q", fields[1], fields[2])
		}
		entry.addresses = append(entry.addresses, address)
	case "servfail":
		if len(fields) != 2 {
			return fmt.Errorf("servfail takes no argument")
		}
		entry.servfail = true
	case "delay":
		if len(fields) != 3 {
			return fmt.Errorf("delay requires one duration")
		}
		delay, err := time.ParseDuration(fields[2])
		if err != nil || delay < 0 {
			return fmt.Errorf("invalid delay %q", fields[2])
		}
		entry.delay = delay
	default:
		return fmt.Errorf("unknown record type %q", fields[1])
	}
	z[name] = entry
	return nil
}

// The encoded name is the key, so a dot inside a wire label never aliases
// a separator in a configured name.
func zoneName(name string) (string, bool) {
	if name == "." {
		return "\x00", true
	}
	name = strings.TrimSuffix(name, ".")
	if len(name) > 253 {
		return "", false
	}
	var wire []byte
	for _, label := range strings.Split(name, ".") {
		if len(label) < 1 || len(label) > 63 {
			return "", false
		}
		wire = append(wire, byte(len(label)))
		for i := 0; i < len(label); i++ {
			c := lowerASCII(label[i])
			if !(c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-' || c == '_') {
				return "", false
			}
			wire = append(wire, c)
		}
	}
	return string(append(wire, 0)), true
}

func lowerASCII(c byte) byte {
	if c >= 'A' && c <= 'Z' {
		return c + ('a' - 'A')
	}
	return c
}
