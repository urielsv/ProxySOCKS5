package hostinfo

import "testing"

func TestEphemeralPorts(t *testing.T) {
	lo, hi, ok := EphemeralPorts()
	if !ok {
		t.Fatal("port range unavailable")
	}
	if lo <= 0 || hi < lo {
		t.Fatalf("range %d-%d", lo, hi)
	}
}
