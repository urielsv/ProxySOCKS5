package main

import (
	"encoding/binary"
	"time"
)

const (
	headerSize = 12
	udpLimit   = 512
	rrHeader   = 12 // Compressed owner followed by TYPE, CLASS, TTL and RDLENGTH.

	typeA    = 1
	typeAAAA = 28
	typeOPT  = 41
	typeANY  = 255
	classIN  = 1

	flagQR = 0x8000
	flagAA = 0x0400
	flagTC = 0x0200
	flagRD = 0x0100
	opcode = 0x7800

	formerr  = 1
	servfail = 2
	nxdomain = 3
	notimp   = 4
)

type question struct {
	key   string
	qtype uint16
	class uint16
	end   int
}

func parseQuestion(packet []byte) (question, bool) {
	var name [255]byte
	for pos := headerSize; pos < len(packet); {
		size := int(packet[pos])
		offset := pos - headerSize
		// Values above 63 are reserved or compression pointers.
		if size > 63 || offset+size >= len(name) || pos+size >= len(packet) {
			return question{}, false
		}
		name[offset] = byte(size)
		pos++
		if size == 0 {
			if len(packet)-pos < 4 {
				return question{}, false
			}
			q := question{key: string(name[:offset+1]), qtype: binary.BigEndian.Uint16(packet[pos:]),
				class: binary.BigEndian.Uint16(packet[pos+2:]), end: pos + 4}
			return q, true
		}
		for i, c := range packet[pos : pos+size] {
			name[offset+1+i] = lowerASCII(c)
		}
		pos += size
	}
	return question{}, false
}

// A resolver may append an EDNS OPT pseudo-record. We accept the request
// without negotiating an extended UDP size or echoing the OPT.
func validAdditional(packet []byte, count uint16) bool {
	if count == 0 {
		return len(packet) == 0
	}
	const optHeader = 11 // Root owner followed by the fixed RR fields.
	if count != 1 || len(packet) < optHeader || packet[0] != 0 ||
		binary.BigEndian.Uint16(packet[1:]) != typeOPT ||
		int(binary.BigEndian.Uint16(packet[9:])) != len(packet)-optHeader {
		return false
	}
	options := packet[optHeader:]
	for len(options) > 0 {
		if len(options) < 4 {
			return false
		}
		size := int(binary.BigEndian.Uint16(options[2:]))
		if size > len(options)-4 {
			return false
		}
		options = options[4+size:]
	}
	return true
}

func responseHeader(packet []byte, flags uint16) []byte {
	out := make([]byte, headerSize, udpLimit)
	copy(out[:2], packet[:2])
	binary.BigEndian.PutUint16(out[2:], flags|flagQR)
	return out
}

// reply returns a complete UDP datagram and an optional delay. A nil reply
// means the input is too short for a header or is already a DNS response.
func (z zone) reply(packet []byte) ([]byte, time.Duration) {
	if len(packet) < headerSize {
		return nil, 0
	}
	flags := binary.BigEndian.Uint16(packet[2:])
	if flags&flagQR != 0 {
		return nil, 0
	}
	q, ok := parseQuestion(packet)
	if flags&opcode != 0 || binary.BigEndian.Uint16(packet[4:]) != 1 ||
		binary.BigEndian.Uint32(packet[6:]) != 0 || !ok ||
		!validAdditional(packet[q.end:], binary.BigEndian.Uint16(packet[10:])) {
		return responseHeader(packet, flags&flagRD|formerr), 0
	}

	out := responseHeader(packet, flags&flagRD|flagAA)
	out[5] = 1
	out = append(out, packet[headerSize:q.end]...)
	if q.class != classIN {
		out[3] = notimp
		return out, 0
	}
	entry, exists := z[q.key]
	if !exists {
		out[3] = nxdomain
		return out, 0
	}
	if entry.servfail {
		out[3] = servfail
		return out, entry.delay
	}
	var count uint16
	for _, addr := range entry.addresses {
		kind := uint16(typeAAAA)
		if addr.Is4() {
			kind = typeA
		}
		if q.qtype != kind && q.qtype != typeANY {
			continue
		}
		ip := addr.AsSlice()
		if len(out)+rrHeader+len(ip) > udpLimit {
			out[2] |= byte(flagTC >> 8)
			break
		}
		out = binary.BigEndian.AppendUint16(out, 0xc00c) // The question starts at byte 12.
		out = binary.BigEndian.AppendUint16(out, kind)
		out = binary.BigEndian.AppendUint16(out, classIN)
		out = binary.BigEndian.AppendUint32(out, 5)
		out = binary.BigEndian.AppendUint16(out, uint16(len(ip)))
		out = append(out, ip...)
		count++
	}
	binary.BigEndian.PutUint16(out[6:], count)
	return out, entry.delay
}
