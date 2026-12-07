package payload

import (
	"bytes"
	"testing"
	"time"
)

func TestEncodeVerifyRoundTrip(t *testing.T) {
	scheduled := time.Unix(1_700_000_000, 123456)
	buf := make([]byte, 64)
	Encode(buf, 7, 3, scheduled)
	got, ok := Verify(buf, 7, 3)
	if !ok {
		t.Fatal("verify rejected a frame it encoded")
	}
	if !got.Equal(scheduled) {
		t.Fatalf("scheduled = %s, want %s", got, scheduled)
	}
}

func TestVerifyDetectsOneCorruptByte(t *testing.T) {
	buf := make([]byte, 40)
	Encode(buf, 1, 9, time.Unix(0, 50))
	buf[len(buf)-1] ^= 0xff
	if _, ok := Verify(buf, 1, 9); ok {
		t.Fatal("corrupt frame verified")
	}
}

func TestVerifyRejectsWrongSeq(t *testing.T) {
	buf := make([]byte, 32)
	Encode(buf, 1, 4, time.Unix(0, 1))
	if _, ok := Verify(buf, 1, 5); ok {
		t.Fatal("wrong seq verified")
	}
}

func TestPatternContinuesAcrossOffsets(t *testing.T) {
	const n = 500
	whole := make([]byte, n)
	Pattern(whole, 0)
	var built []byte
	for off := 0; off < n; {
		chunk := 17
		if off+chunk > n {
			chunk = n - off
		}
		part := make([]byte, chunk)
		Pattern(part, uint64(off))
		built = append(built, part...)
		off += chunk
	}
	if !bytes.Equal(whole, built) {
		t.Fatal("pattern split by offset does not match one fill")
	}
}
