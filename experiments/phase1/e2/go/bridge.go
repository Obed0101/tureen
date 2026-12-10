// E2 bridge, Go port of ../rust/src/lib.rs. Implements ../SPEC.md.
// Safe Go only (no unsafe, no reflection); the C-ABI entry point is in
// capi.go. Throwaway experiment code.
package main

import (
	"bytes"
	"strconv"
)

const (
	maxInput   = 1 << 20
	maxDepth   = 32
	maxSafeInt = 9007199254740991
)

type kind int

const (
	kNull kind = iota
	kBool
	kNum
	kStr
	kArr
	kObj
)

type field struct {
	key []byte
	val *value
}

type value struct {
	kind   kind
	b      bool
	s      []byte // Num token or Str bytes
	items  []*value
	fields []field
}

type parser struct {
	b []byte
	i int
}

func (p *parser) ws() {
	for p.i < len(p.b) {
		switch p.b[p.i] {
		case ' ', '\t', '\n', '\r':
			p.i++
		default:
			return
		}
	}
}

func (p *parser) peek() int {
	if p.i < len(p.b) {
		return int(p.b[p.i])
	}
	return -1
}

func (p *parser) next() (int, bool) {
	c := p.peek()
	if c < 0 {
		return 0, false
	}
	p.i++
	return c, true
}

func (p *parser) value(depth int) (*value, bool) {
	p.ws()
	c := p.peek()
	switch {
	case c == '{':
		if depth+1 > maxDepth {
			return nil, false
		}
		p.i++
		v := &value{kind: kObj}
		p.ws()
		if p.peek() == '}' {
			p.i++
			return v, true
		}
		for {
			p.ws()
			if p.peek() != '"' {
				return nil, false
			}
			k, ok := p.str()
			if !ok {
				return nil, false
			}
			for _, f := range v.fields {
				if bytes.Equal(f.key, k) {
					return nil, false
				}
			}
			p.ws()
			if d, ok := p.next(); !ok || d != ':' {
				return nil, false
			}
			x, ok := p.value(depth + 1)
			if !ok {
				return nil, false
			}
			v.fields = append(v.fields, field{k, x})
			p.ws()
			d, ok := p.next()
			if !ok {
				return nil, false
			}
			if d == '}' {
				return v, true
			}
			if d != ',' {
				return nil, false
			}
		}
	case c == '[':
		if depth+1 > maxDepth {
			return nil, false
		}
		p.i++
		v := &value{kind: kArr}
		p.ws()
		if p.peek() == ']' {
			p.i++
			return v, true
		}
		for {
			x, ok := p.value(depth + 1)
			if !ok {
				return nil, false
			}
			v.items = append(v.items, x)
			p.ws()
			d, ok := p.next()
			if !ok {
				return nil, false
			}
			if d == ']' {
				return v, true
			}
			if d != ',' {
				return nil, false
			}
		}
	case c == '"':
		s, ok := p.str()
		return &value{kind: kStr, s: s}, ok
	case c == 't':
		return &value{kind: kBool, b: true}, p.lit("true")
	case c == 'f':
		return &value{kind: kBool}, p.lit("false")
	case c == 'n':
		return &value{kind: kNull}, p.lit("null")
	case c == '-' || (c >= '0' && c <= '9'):
		return p.number()
	}
	return nil, false
}

func (p *parser) lit(w string) bool {
	if !bytes.HasPrefix(p.b[p.i:], []byte(w)) {
		return false
	}
	p.i += len(w)
	return true
}

func (p *parser) digits() int {
	s := p.i
	for c := p.peek(); c >= '0' && c <= '9'; c = p.peek() {
		p.i++
	}
	return p.i - s
}

func (p *parser) number() (*value, bool) {
	start := p.i
	if p.peek() == '-' {
		p.i++
	}
	switch c := p.peek(); {
	case c == '0':
		p.i++
	case c >= '1' && c <= '9':
		p.digits()
	default:
		return nil, false
	}
	if p.peek() == '.' {
		p.i++
		if p.digits() == 0 {
			return nil, false
		}
	}
	if c := p.peek(); c == 'e' || c == 'E' {
		p.i++
		if c := p.peek(); c == '+' || c == '-' {
			p.i++
		}
		if p.digits() == 0 {
			return nil, false
		}
	}
	return &value{kind: kNum, s: p.b[start:p.i]}, true
}

func (p *parser) hex4() (uint32, bool) {
	var v uint32
	for k := 0; k < 4; k++ {
		c, ok := p.next()
		if !ok {
			return 0, false
		}
		var d uint32
		switch {
		case c >= '0' && c <= '9':
			d = uint32(c - '0')
		case c >= 'a' && c <= 'f':
			d = uint32(c - 'a' + 10)
		case c >= 'A' && c <= 'F':
			d = uint32(c - 'A' + 10)
		default:
			return 0, false
		}
		v = v*16 + d
	}
	return v, true
}

func pushUTF8(s []byte, cp uint32) []byte {
	switch {
	case cp < 0x80:
		return append(s, byte(cp))
	case cp < 0x800:
		return append(s, byte(0xC0|cp>>6), byte(0x80|cp&0x3F))
	case cp < 0x10000:
		return append(s, byte(0xE0|cp>>12), byte(0x80|(cp>>6)&0x3F), byte(0x80|cp&0x3F))
	}
	return append(s, byte(0xF0|cp>>18), byte(0x80|(cp>>12)&0x3F), byte(0x80|(cp>>6)&0x3F), byte(0x80|cp&0x3F))
}

func (p *parser) str() ([]byte, bool) {
	p.i++ // opening quote
	s := []byte{}
	for {
		c, ok := p.next()
		if !ok {
			return nil, false
		}
		switch {
		case c == '"':
			return s, true
		case c == '\\':
			e, ok := p.next()
			if !ok {
				return nil, false
			}
			switch e {
			case '"', '\\', '/':
				s = append(s, byte(e))
			case 'b':
				s = append(s, 8)
			case 'f':
				s = append(s, 12)
			case 'n':
				s = append(s, '\n')
			case 'r':
				s = append(s, '\r')
			case 't':
				s = append(s, '\t')
			case 'u':
				cp, ok := p.hex4()
				if !ok {
					return nil, false
				}
				if cp >= 0xD800 && cp <= 0xDBFF {
					if x, ok := p.next(); !ok || x != '\\' {
						return nil, false
					}
					if y, ok := p.next(); !ok || y != 'u' {
						return nil, false
					}
					lo, ok := p.hex4()
					if !ok || lo < 0xDC00 || lo > 0xDFFF {
						return nil, false
					}
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00)
				} else if cp >= 0xDC00 && cp <= 0xDFFF {
					return nil, false
				}
				s = pushUTF8(s, cp)
			default:
				return nil, false
			}
		case c < 0x20:
			return nil, false
		case c < 0x80:
			s = append(s, byte(c))
		default:
			var n, lo, hi int
			switch {
			case c >= 0xC2 && c <= 0xDF:
				n, lo, hi = 1, 0x80, 0xBF
			case c == 0xE0:
				n, lo, hi = 2, 0xA0, 0xBF
			case (c >= 0xE1 && c <= 0xEC) || c == 0xEE || c == 0xEF:
				n, lo, hi = 2, 0x80, 0xBF
			case c == 0xED:
				n, lo, hi = 2, 0x80, 0x9F
			case c == 0xF0:
				n, lo, hi = 3, 0x90, 0xBF
			case c >= 0xF1 && c <= 0xF3:
				n, lo, hi = 3, 0x80, 0xBF
			case c == 0xF4:
				n, lo, hi = 3, 0x80, 0x8F
			default:
				return nil, false
			}
			s = append(s, byte(c))
			for k := 0; k < n; k++ {
				d, ok := p.next()
				if !ok {
					return nil, false
				}
				a, z := 0x80, 0xBF
				if k == 0 {
					a, z = lo, hi
				}
				if d < a || d > z {
					return nil, false
				}
				s = append(s, byte(d))
			}
		}
	}
}

func parse(b []byte) (*value, bool) {
	p := &parser{b: b}
	v, ok := p.value(0)
	if !ok {
		return nil, false
	}
	p.ws()
	return v, p.i == len(b)
}

// ---- output -----------------------------------------------------------------

func writeStr(o []byte, s []byte) []byte {
	const hex = "0123456789abcdef"
	o = append(o, '"')
	for _, c := range s {
		switch {
		case c == '"':
			o = append(o, `\"`...)
		case c == '\\':
			o = append(o, `\\`...)
		case c == 8:
			o = append(o, `\b`...)
		case c == 12:
			o = append(o, `\f`...)
		case c == '\n':
			o = append(o, `\n`...)
		case c == '\r':
			o = append(o, `\r`...)
		case c == '\t':
			o = append(o, `\t`...)
		case c < 0x20:
			o = append(o, '\\', 'u', '0', '0', hex[c>>4], hex[c&15])
		default:
			o = append(o, c)
		}
	}
	return append(o, '"')
}

func writeValue(o []byte, v *value) []byte {
	switch v.kind {
	case kNull:
		return append(o, "null"...)
	case kBool:
		if v.b {
			return append(o, "true"...)
		}
		return append(o, "false"...)
	case kNum:
		return append(o, v.s...)
	case kStr:
		return writeStr(o, v.s)
	case kArr:
		o = append(o, '[')
		for i, x := range v.items {
			if i > 0 {
				o = append(o, ',')
			}
			o = writeValue(o, x)
		}
		return append(o, ']')
	}
	o = append(o, '{')
	for i, f := range v.fields {
		if i > 0 {
			o = append(o, ',')
		}
		o = writeStr(o, f.key)
		o = append(o, ':')
		o = writeValue(o, f.val)
	}
	return append(o, '}')
}

func okPrefix(id []byte) []byte {
	o := append([]byte(`{"id":`), id...)
	return append(o, `,"ok":true,"value":`...)
}

func respondErr(id []byte, code string) []byte {
	if id == nil {
		id = []byte("null")
	}
	o := append([]byte(`{"id":`), id...)
	o = append(o, `,"ok":false,"error":{"code":"`...)
	o = append(o, code...)
	return append(o, `"}}`...)
}

// ---- dispatch ---------------------------------------------------------------

func get(fs []field, key string) *value {
	for _, f := range fs {
		if string(f.key) == key {
			return f.val
		}
	}
	return nil
}

func only(fs []field, allowed ...string) bool {
	for _, f := range fs {
		ok := false
		for _, a := range allowed {
			ok = ok || string(f.key) == a
		}
		if !ok {
			return false
		}
	}
	return true
}

func isSafeID(t []byte) bool {
	if len(t) == 0 || len(t) > 16 || (t[0] == '0' && len(t) > 1) {
		return false
	}
	var v uint64
	for _, c := range t {
		if c < '0' || c > '9' {
			return false
		}
		v = v*10 + uint64(c-'0')
	}
	return v <= maxSafeInt
}

func normalize(p []byte) ([]byte, bool) {
	absolute := len(p) > 0 && p[0] == '/'
	var stack [][]byte
	for _, seg := range bytes.Split(p, []byte("/")) {
		if len(seg) == 0 || string(seg) == "." {
			continue
		}
		if string(seg) == ".." {
			if len(stack) > 0 {
				stack = stack[:len(stack)-1]
			} else if !absolute {
				return nil, false
			}
		} else {
			stack = append(stack, seg)
		}
	}
	out := []byte{}
	if absolute {
		out = append(out, '/')
	} else if len(stack) == 0 {
		out = append(out, '.')
	}
	return append(out, bytes.Join(stack, []byte("/"))...), true
}

func utf16Len(s []byte) int {
	n := 0
	for _, c := range s {
		if c&0xC0 != 0x80 {
			n++
		}
		if c >= 0xF0 {
			n++
		}
	}
	return n
}

func handle(input []byte) []byte {
	if len(input) > maxInput {
		return respondErr(nil, "too_large")
	}
	root, ok := parse(input)
	if !ok {
		return respondErr(nil, "parse_error")
	}
	if root.kind != kObj {
		return respondErr(nil, "invalid_request")
	}
	idv := get(root.fields, "id")
	if idv == nil || idv.kind != kNum || !isSafeID(idv.s) {
		return respondErr(nil, "invalid_request")
	}
	id := idv.s
	if !only(root.fields, "id", "op", "args") {
		return respondErr(id, "invalid_request")
	}
	opv := get(root.fields, "op")
	if opv == nil || opv.kind != kStr {
		return respondErr(id, "invalid_request")
	}
	argv := get(root.fields, "args")
	if argv == nil || argv.kind != kObj {
		return respondErr(id, "invalid_request")
	}
	args := argv.fields
	switch string(opv.s) {
	case "app.version":
		if len(args) != 0 {
			return respondErr(id, "invalid_args")
		}
		return append(writeStr(okPrefix(id), []byte("0.1.0")), '}')
	case "path.join":
		if !only(args, "parts") {
			return respondErr(id, "invalid_args")
		}
		parts := get(args, "parts")
		if parts == nil || parts.kind != kArr || len(parts.items) == 0 || len(parts.items) > 16 {
			return respondErr(id, "invalid_args")
		}
		var joined []byte
		for i, part := range parts.items {
			if part.kind != kStr || len(part.s) == 0 || len(part.s) > 255 || bytes.IndexByte(part.s, 0) >= 0 {
				return respondErr(id, "invalid_args")
			}
			if i > 0 {
				joined = append(joined, '/')
			}
			joined = append(joined, part.s...)
		}
		n, ok := normalize(joined)
		if !ok {
			return respondErr(id, "invalid_args")
		}
		return append(writeStr(okPrefix(id), n), '}')
	case "fs.readTextFile":
		if !only(args, "path") {
			return respondErr(id, "invalid_args")
		}
		path := get(args, "path")
		if path == nil || path.kind != kStr || len(path.s) == 0 || len(path.s) > 4096 ||
			bytes.IndexByte(path.s, 0) >= 0 || path.s[0] != '/' {
			return respondErr(id, "invalid_args")
		}
		n, ok := normalize(path.s)
		if !ok {
			return respondErr(id, "invalid_args")
		}
		if string(n) != "/app/data" && !bytes.HasPrefix(n, []byte("/app/data/")) {
			return respondErr(id, "permission_denied")
		}
		return append(writeStr(okPrefix(id), n), '}')
	case "event.emit":
		if !only(args, "event", "payload") {
			return respondErr(id, "invalid_args")
		}
		ev := get(args, "event")
		good := ev != nil && ev.kind == kStr && len(ev.s) > 0 && len(ev.s) <= 64
		if good {
			for _, c := range ev.s {
				good = good && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ':' || c == '_' || c == '-')
			}
		}
		if !good {
			return respondErr(id, "invalid_args")
		}
		payload := get(args, "payload")
		if payload == nil {
			return respondErr(id, "invalid_args")
		}
		o := append(okPrefix(id), `{"event":`...)
		o = writeStr(o, ev.s)
		o = append(o, `,"payload":`...)
		o = writeValue(o, payload)
		return append(o, "}}"...)
	case "clipboard.writeText":
		if !only(args, "text") {
			return respondErr(id, "invalid_args")
		}
		text := get(args, "text")
		if text == nil || text.kind != kStr || len(text.s) > 65536 {
			return respondErr(id, "invalid_args")
		}
		return append(strconv.AppendInt(okPrefix(id), int64(utf16Len(text.s)), 10), '}')
	}
	return respondErr(id, "unknown_op")
}
