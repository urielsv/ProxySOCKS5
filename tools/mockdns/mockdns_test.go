package main

import (
	"bytes"
	"context"
	"encoding/binary"
	"net"
	"strings"
	"testing"
	"time"
)

func query(name string, qtype uint16) []byte {
	packet := []byte{0x12, 0x34, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0}
	for _, label := range strings.Split(name, ".") {
		packet = append(packet, byte(len(label)))
		packet = append(packet, label...)
	}
	packet = append(packet, 0)
	packet = binary.BigEndian.AppendUint16(packet, qtype)
	return binary.BigEndian.AppendUint16(packet, 1)
}

func zoneFor(t *testing.T, input string) zone {
	t.Helper()
	z, err := readZone(strings.NewReader(input))
	if err != nil {
		t.Fatal(err)
	}
	return z
}

// Spec 0006 criteria 5–6 (FR-006, FR-007).
func TestAnswerTypesAndOrder(t *testing.T) {
	z := zoneFor(t, "# fixture\nMulti.lab.test. A 192.0.2.2\n"+
		"multi.lab.test AAAA 2001:db8::1\nmulti.lab.test A 192.0.2.1 # second A\n"+
		"v4.lab.test A 192.0.2.9\nerror.lab.test servfail\n")
	for _, tc := range []struct {
		name  string
		qtype uint16
		rcode byte
		want  []string
	}{
		{"mULTI.lab.test", 1, 0, []string{"192.0.2.2", "192.0.2.1"}},
		{"multi.lab.test", 28, 0, []string{"2001:db8::1"}},
		{"multi.lab.test", 255, 0, []string{"192.0.2.2", "2001:db8::1", "192.0.2.1"}},
		{"missing.lab.test", 1, 3, nil},
		{"v4.lab.test", 28, 0, nil},
		{"error.lab.test", 1, 2, nil},
	} {
		t.Run(tc.name+"/"+strings.Join(tc.want, ","), func(t *testing.T) {
			q := query(tc.name, tc.qtype)
			got, _ := z.reply(q)
			if len(got) < len(q) || got[0] != 0x12 || got[1] != 0x34 || got[2]&0x85 != 0x85 ||
				got[3]&0xf != tc.rcode || !bytes.Equal(got[12:len(q)], q[12:]) ||
				int(binary.BigEndian.Uint16(got[6:])) != len(tc.want) {
				t.Fatalf("unexpected response: %x", got)
			}
			at := len(q)
			for _, want := range tc.want {
				if at+12 > len(got) || binary.BigEndian.Uint16(got[at:]) != 0xc00c ||
					binary.BigEndian.Uint16(got[at+4:]) != 1 ||
					binary.BigEndian.Uint32(got[at+6:]) != 5 {
					t.Fatalf("invalid record: %x", got[at:])
				}
				ip := net.ParseIP(want)
				wantType := uint16(28)
				if v4 := ip.To4(); v4 != nil {
					ip, wantType = v4, 1
				}
				size := int(binary.BigEndian.Uint16(got[at+10:]))
				at += 12
				if size != len(ip) || at+size > len(got) ||
					binary.BigEndian.Uint16(got[at-10:]) != wantType || !bytes.Equal(got[at:at+size], ip) {
					t.Fatalf("expected %s at offset %d: %x", want, at, got)
				}
				at += size
			}
			if at != len(got) {
				t.Fatalf("unexpected trailing data: %x", got[at:])
			}
		})
	}
}

// Spec 0006 criterion 7 (FR-006).
func TestMalformedPacketsAndTruncation(t *testing.T) {
	z := zoneFor(t, strings.Repeat("many.lab.test A 192.0.2.1\n", 50))
	q := query("many.lab.test", 1)
	got, _ := z.reply(q)
	count := (512 - len(q)) / 16
	if len(got) != len(q)+count*16 || got[2]&2 == 0 || int(binary.BigEndian.Uint16(got[6:])) != count {
		t.Fatalf("invalid truncated reply: length %d, header %x", len(got), got[:min(len(got), 12)])
	}

	for _, tc := range []struct {
		name   string
		mutate func([]byte) []byte
		drop   bool
	}{
		{"short header", func(q []byte) []byte { return q[:11] }, true},
		{"response", func(q []byte) []byte { q[2] |= 0x80; return q }, true},
		{"two questions", func(q []byte) []byte { q[5] = 2; return q }, false},
		{"compression pointer", func(q []byte) []byte { q[12] = 0xc0; return q }, false},
		{"truncated label", func(q []byte) []byte { return q[:15] }, false},
		{"missing question footer", func(q []byte) []byte { return q[:len(q)-1] }, false},
		{"unknown opcode", func(q []byte) []byte { q[2] |= 0x08; return q }, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			got, _ := z.reply(tc.mutate(bytes.Clone(q)))
			if tc.drop {
				if len(got) != 0 {
					t.Fatalf("expected drop, got %x", got)
				}
			} else if len(got) != 12 || got[2]&0x80 == 0 || got[3]&0xf != 1 || got[5] != 0 {
				t.Fatalf("expected header-only FORMERR, got %x", got)
			}
		})
	}
}

func startTestServer(t *testing.T, z zone) (string, context.CancelFunc, <-chan error) {
	t.Helper()
	conn, err := net.ListenPacket("udp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	addr := conn.LocalAddr().String()
	go func() { done <- serve(ctx, conn, z); close(done) }()
	t.Cleanup(func() {
		cancel()
		select {
		case err := <-done:
			if err != nil {
				t.Errorf("server shutdown: %v", err)
			}
		case <-time.After(2 * time.Second):
			t.Error("server did not shut down")
		}
	})
	return addr, cancel, done
}

// Spec 0006 criteria 5–6 (FR-006, FR-007, NFR-008).
func TestResolverRoundTrip(t *testing.T) {
	addr, _, _ := startTestServer(t, zoneFor(t, "dual.lab.test A 192.0.2.7\ndual.lab.test AAAA 2001:db8::7\n"))
	r := net.Resolver{PreferGo: true, Dial: func(ctx context.Context, network, _ string) (net.Conn, error) {
		return (&net.Dialer{}).DialContext(ctx, network, addr)
	}}
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	for _, tc := range []struct{ network, ip string }{{"ip4", "192.0.2.7"}, {"ip6", "2001:db8::7"}} {
		addrs, err := r.LookupNetIP(ctx, tc.network, "DUAL.lab.test.")
		if err != nil || len(addrs) != 1 || addrs[0].String() != tc.ip {
			t.Fatalf("%s: %v, %v", tc.network, addrs, err)
		}
	}
}

// Spec 0006 criterion 6 (FR-007, NFR-008).
func TestDelayedQueryDoesNotHoldUpAnotherQuery(t *testing.T) {
	const wait = 250 * time.Millisecond
	z := zoneFor(t, "slow.lab.test A 192.0.2.1\nslow.lab.test delay 250ms\nfast.lab.test A 192.0.2.2\n")
	addr, _, _ := startTestServer(t, z)
	conn, err := net.Dial("udp", addr)
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	if err := conn.SetDeadline(time.Now().Add(3 * time.Second)); err != nil {
		t.Fatal(err)
	}
	slow, fast := query("slow.lab.test", 1), query("fast.lab.test", 1)
	fast[1] = 0x35
	start := time.Now()
	for _, packet := range [][]byte{slow, fast} {
		if _, err := conn.Write(packet); err != nil {
			t.Fatal(err)
		}
	}
	var buf [512]byte
	for _, id := range []byte{0x35, 0x34} {
		n, err := conn.Read(buf[:])
		if err != nil || n < 12 || buf[1] != id {
			t.Fatalf("expected reply %x: %x, %v", id, buf[:n], err)
		}
	}
	if elapsed := time.Since(start); elapsed < wait {
		t.Fatalf("delay ended after %s, expected at least %s", elapsed, wait)
	}
}

// Spec 0006 criteria 5–6 (FR-006, FR-007, NFR-008).
func TestZoneRejectsMalformedLines(t *testing.T) {
	for _, line := range []string{
		"a..test A 192.0.2.7",
		strings.Repeat("x", 64) + ".test A 192.0.2.7",
		"a.test AAAA 192.0.2.7",
		"a.test A 2001:db8::7",
		"a.test AAAA fe80::1%eth0",
		"a.test delay -1s",
		"a.test delay",
		"a.test servfail extra",
		"a.test TXT unsupported",
	} {
		_, err := readZone(strings.NewReader("# comment\n" + line))
		if err == nil || !strings.Contains(err.Error(), "line 2") {
			t.Errorf("expected line 2 error for %q, got %v", line, err)
		}
	}
}

// Spec 0006 criteria 6–7 (NFR-008).
func TestShutdownCancelsPendingDelay(t *testing.T) {
	addr, cancel, done := startTestServer(t, zoneFor(t, "slow.lab.test delay 1h\nfast.lab.test A 192.0.2.1\n"))
	conn, err := net.Dial("udp", addr)
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	if err := conn.SetDeadline(time.Now().Add(2 * time.Second)); err != nil {
		t.Fatal(err)
	}
	for _, name := range []string{"slow.lab.test", "fast.lab.test"} {
		if _, err := conn.Write(query(name, 1)); err != nil {
			t.Fatal(err)
		}
	}
	var buf [512]byte
	if _, err := conn.Read(buf[:]); err != nil {
		t.Fatal(err)
	}
	cancel()
	select {
	case err := <-done:
		if err != nil {
			t.Fatal(err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("server waited on a pending DNS delay")
	}
}
