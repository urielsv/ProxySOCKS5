// Package payload frames the bytes a load-generator session echoes.
// The tail is the same stream the source mock writes, so a bulk check and a
// heartbeat check share one pattern.
package payload

import (
	"encoding/binary"
	"time"
)

// FrameMin is magic + session + sequence + scheduled time, in bytes.
const FrameMin = 24

var magic = [4]byte{'S', '5', 'P', '1'}

// Encode writes one frame into buf. buf must be at least FrameMin bytes.
// Bytes after the header are Pattern at offset seq.
func Encode(buf []byte, session uint32, seq uint64, scheduled time.Time) {
	if len(buf) < FrameMin {
		panic("payload: buffer shorter than FrameMin")
	}
	copy(buf[:4], magic[:])
	binary.BigEndian.PutUint32(buf[4:8], session)
	binary.BigEndian.PutUint64(buf[8:16], seq)
	binary.BigEndian.PutUint64(buf[16:24], uint64(scheduled.UnixNano()))
	Pattern(buf[FrameMin:], seq)
}

// Verify reports the scheduled time when buf is the frame for session and seq.
func Verify(buf []byte, session uint32, seq uint64) (time.Time, bool) {
	if len(buf) < FrameMin || buf[0] != magic[0] || buf[1] != magic[1] || buf[2] != magic[2] || buf[3] != magic[3] {
		return time.Time{}, false
	}
	if binary.BigEndian.Uint32(buf[4:8]) != session {
		return time.Time{}, false
	}
	if binary.BigEndian.Uint64(buf[8:16]) != seq {
		return time.Time{}, false
	}
	for i, b := range buf[FrameMin:] {
		if b != patternByte(seq, i) {
			return time.Time{}, false
		}
	}
	ns := int64(binary.BigEndian.Uint64(buf[16:24]))
	return time.Unix(0, ns), true
}

// Pattern fills dst with the source stream: byte i is (offset+i) mod 251.
func Pattern(dst []byte, offset uint64) {
	for i := range dst {
		dst[i] = patternByte(offset, i)
	}
}

func patternByte(offset uint64, i int) byte {
	return byte((offset + uint64(i)) % 251)
}
