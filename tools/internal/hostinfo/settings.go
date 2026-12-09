package hostinfo

import (
	"bufio"
	"fmt"
	"os"
	"strconv"
	"strings"
)

func readSettings(path string) (map[string]any, error) {
	file, err := os.Open(path)
	if err != nil {
		return nil, fmt.Errorf("read SETTINGS output: %w", err)
	}
	defer file.Close()
	settings := make(map[string]any)
	scanner := bufio.NewScanner(file)
	scanner.Buffer(make([]byte, 512), 512)
	for scanner.Scan() {
		key, raw, _ := strings.Cut(scanner.Text(), " ")
		value, valid := settingValue(key, raw)
		name := strings.ReplaceAll(key, "-", "_")
		if _, duplicate := settings[name]; !valid || duplicate {
			return nil, fmt.Errorf("invalid SETTINGS line %d", len(settings)+1)
		}
		settings[name] = value
	}
	if err := scanner.Err(); err != nil {
		return nil, fmt.Errorf("read SETTINGS output: %w", err)
	}
	if len(settings) == 0 {
		return nil, fmt.Errorf("empty SETTINGS output")
	}
	return settings, nil
}

// Setting names and bounds follow S5MP v1 section 6.
func settingValue(key, raw string) (any, bool) {
	bounds := map[string][2]uint64{
		"max-clients": {1, 65535}, "io-buffer-size": {512, 65536},
		"handshake-timeout": {1, 600}, "resolve-timeout": {1, 60},
		"connect-timeout": {1, 60}, "idle-timeout": {1, 86400},
		"mgmt-idle-timeout": {10, 86400},
	}
	if limit, ok := bounds[key]; ok {
		value, err := strconv.ParseUint(raw, 10, 32)
		return value, err == nil && value >= limit[0] && value <= limit[1]
	}
	switch key {
	case "no-auth", "allow-loopback", "keep-sessions-on-delete", "dissectors":
		return raw == "on", raw == "on" || raw == "off"
	case "log-level":
		return raw, raw == "error" || raw == "warn" || raw == "info" || raw == "debug"
	default:
		return nil, false
	}
}
