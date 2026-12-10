//! E2 bridge, candidate R: hand-written parser and dispatcher in safe Rust.
//! Implements ../SPEC.md. Throwaway experiment code.

const MAX_INPUT: usize = 1 << 20;
const MAX_DEPTH: usize = 32;
const MAX_SAFE_INT: u64 = 9_007_199_254_740_991;

enum Value {
    Null,
    Bool(bool),
    Num(Vec<u8>),
    Str(Vec<u8>),
    Arr(Vec<Value>),
    Obj(Vec<(Vec<u8>, Value)>),
}

struct Parser<'a> {
    b: &'a [u8],
    i: usize,
}

type P<T> = Result<T, ()>;

impl<'a> Parser<'a> {
    fn ws(&mut self) {
        while self.i < self.b.len() && matches!(self.b[self.i], b' ' | b'\t' | b'\n' | b'\r') {
            self.i += 1;
        }
    }

    fn peek(&self) -> Option<u8> {
        self.b.get(self.i).copied()
    }

    fn next(&mut self) -> P<u8> {
        let c = self.peek().ok_or(())?;
        self.i += 1;
        Ok(c)
    }

    fn value(&mut self, depth: usize) -> P<Value> {
        self.ws();
        match self.peek().ok_or(())? {
            b'{' => {
                if depth + 1 > MAX_DEPTH {
                    return Err(());
                }
                self.i += 1;
                let mut fields: Vec<(Vec<u8>, Value)> = Vec::new();
                self.ws();
                if self.peek() == Some(b'}') {
                    self.i += 1;
                    return Ok(Value::Obj(fields));
                }
                loop {
                    self.ws();
                    if self.peek() != Some(b'"') {
                        return Err(());
                    }
                    let k = self.string()?;
                    if fields.iter().any(|(kk, _)| *kk == k) {
                        return Err(());
                    }
                    self.ws();
                    if self.next()? != b':' {
                        return Err(());
                    }
                    let v = self.value(depth + 1)?;
                    fields.push((k, v));
                    self.ws();
                    match self.next()? {
                        b',' => {}
                        b'}' => return Ok(Value::Obj(fields)),
                        _ => return Err(()),
                    }
                }
            }
            b'[' => {
                if depth + 1 > MAX_DEPTH {
                    return Err(());
                }
                self.i += 1;
                let mut items = Vec::new();
                self.ws();
                if self.peek() == Some(b']') {
                    self.i += 1;
                    return Ok(Value::Arr(items));
                }
                loop {
                    items.push(self.value(depth + 1)?);
                    self.ws();
                    match self.next()? {
                        b',' => {}
                        b']' => return Ok(Value::Arr(items)),
                        _ => return Err(()),
                    }
                }
            }
            b'"' => Ok(Value::Str(self.string()?)),
            b't' => self.lit(b"true", Value::Bool(true)),
            b'f' => self.lit(b"false", Value::Bool(false)),
            b'n' => self.lit(b"null", Value::Null),
            b'-' | b'0'..=b'9' => self.number(),
            _ => Err(()),
        }
    }

    fn lit(&mut self, word: &[u8], v: Value) -> P<Value> {
        if self.b[self.i..].starts_with(word) {
            self.i += word.len();
            Ok(v)
        } else {
            Err(())
        }
    }

    fn digits(&mut self) -> usize {
        let s = self.i;
        while matches!(self.peek(), Some(b'0'..=b'9')) {
            self.i += 1;
        }
        self.i - s
    }

    fn number(&mut self) -> P<Value> {
        let start = self.i;
        if self.peek() == Some(b'-') {
            self.i += 1;
        }
        match self.peek() {
            Some(b'0') => self.i += 1,
            Some(b'1'..=b'9') => {
                self.digits();
            }
            _ => return Err(()),
        }
        if self.peek() == Some(b'.') {
            self.i += 1;
            if self.digits() == 0 {
                return Err(());
            }
        }
        if matches!(self.peek(), Some(b'e' | b'E')) {
            self.i += 1;
            if matches!(self.peek(), Some(b'+' | b'-')) {
                self.i += 1;
            }
            if self.digits() == 0 {
                return Err(());
            }
        }
        Ok(Value::Num(self.b[start..self.i].to_vec()))
    }

    fn hex4(&mut self) -> P<u32> {
        let mut v = 0u32;
        for _ in 0..4 {
            let c = self.next()?;
            let d = match c {
                b'0'..=b'9' => c - b'0',
                b'a'..=b'f' => c - b'a' + 10,
                b'A'..=b'F' => c - b'A' + 10,
                _ => return Err(()),
            };
            v = v * 16 + d as u32;
        }
        Ok(v)
    }

    fn string(&mut self) -> P<Vec<u8>> {
        self.i += 1; // opening quote
        let mut s = Vec::new();
        loop {
            let c = self.next()?;
            match c {
                b'"' => return Ok(s),
                b'\\' => {
                    let e = self.next()?;
                    match e {
                        b'"' | b'\\' | b'/' => s.push(e),
                        b'b' => s.push(8),
                        b'f' => s.push(12),
                        b'n' => s.push(b'\n'),
                        b'r' => s.push(b'\r'),
                        b't' => s.push(b'\t'),
                        b'u' => {
                            let mut cp = self.hex4()?;
                            if (0xD800..=0xDBFF).contains(&cp) {
                                if self.next()? != b'\\' || self.next()? != b'u' {
                                    return Err(());
                                }
                                let lo = self.hex4()?;
                                if !(0xDC00..=0xDFFF).contains(&lo) {
                                    return Err(());
                                }
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            } else if (0xDC00..=0xDFFF).contains(&cp) {
                                return Err(());
                            }
                            push_utf8(&mut s, cp);
                        }
                        _ => return Err(()),
                    }
                }
                0..=0x1F => return Err(()),
                0x20..=0x7F => s.push(c),
                _ => {
                    let (n, lo, hi) = match c {
                        0xC2..=0xDF => (1, 0x80, 0xBF),
                        0xE0 => (2, 0xA0, 0xBF),
                        0xE1..=0xEC | 0xEE..=0xEF => (2, 0x80, 0xBF),
                        0xED => (2, 0x80, 0x9F),
                        0xF0 => (3, 0x90, 0xBF),
                        0xF1..=0xF3 => (3, 0x80, 0xBF),
                        0xF4 => (3, 0x80, 0x8F),
                        _ => return Err(()),
                    };
                    s.push(c);
                    for k in 0..n {
                        let d = self.next()?;
                        let (a, z) = if k == 0 { (lo, hi) } else { (0x80, 0xBF) };
                        if d < a || d > z {
                            return Err(());
                        }
                        s.push(d);
                    }
                }
            }
        }
    }
}

fn push_utf8(s: &mut Vec<u8>, cp: u32) {
    if cp < 0x80 {
        s.push(cp as u8);
    } else if cp < 0x800 {
        s.push(0xC0 | (cp >> 6) as u8);
        s.push(0x80 | (cp & 0x3F) as u8);
    } else if cp < 0x10000 {
        s.push(0xE0 | (cp >> 12) as u8);
        s.push(0x80 | ((cp >> 6) & 0x3F) as u8);
        s.push(0x80 | (cp & 0x3F) as u8);
    } else {
        s.push(0xF0 | (cp >> 18) as u8);
        s.push(0x80 | ((cp >> 12) & 0x3F) as u8);
        s.push(0x80 | ((cp >> 6) & 0x3F) as u8);
        s.push(0x80 | (cp & 0x3F) as u8);
    }
}

fn parse(b: &[u8]) -> P<Value> {
    let mut p = Parser { b, i: 0 };
    let v = p.value(0)?;
    p.ws();
    if p.i != b.len() {
        return Err(());
    }
    Ok(v)
}

// ---- output -------------------------------------------------------------

fn write_str(o: &mut Vec<u8>, s: &[u8]) {
    const HEX: &[u8; 16] = b"0123456789abcdef";
    o.push(b'"');
    for &c in s {
        match c {
            b'"' => o.extend_from_slice(b"\\\""),
            b'\\' => o.extend_from_slice(b"\\\\"),
            8 => o.extend_from_slice(b"\\b"),
            12 => o.extend_from_slice(b"\\f"),
            b'\n' => o.extend_from_slice(b"\\n"),
            b'\r' => o.extend_from_slice(b"\\r"),
            b'\t' => o.extend_from_slice(b"\\t"),
            0..=0x1F => {
                o.extend_from_slice(b"\\u00");
                o.push(HEX[(c >> 4) as usize]);
                o.push(HEX[(c & 15) as usize]);
            }
            _ => o.push(c),
        }
    }
    o.push(b'"');
}

fn write_value(o: &mut Vec<u8>, v: &Value) {
    match v {
        Value::Null => o.extend_from_slice(b"null"),
        Value::Bool(true) => o.extend_from_slice(b"true"),
        Value::Bool(false) => o.extend_from_slice(b"false"),
        Value::Num(t) => o.extend_from_slice(t),
        Value::Str(s) => write_str(o, s),
        Value::Arr(items) => {
            o.push(b'[');
            for (i, x) in items.iter().enumerate() {
                if i > 0 {
                    o.push(b',');
                }
                write_value(o, x);
            }
            o.push(b']');
        }
        Value::Obj(fields) => {
            o.push(b'{');
            for (i, (k, x)) in fields.iter().enumerate() {
                if i > 0 {
                    o.push(b',');
                }
                write_str(o, k);
                o.push(b':');
                write_value(o, x);
            }
            o.push(b'}');
        }
    }
}

fn respond_ok(id: &[u8], value: impl FnOnce(&mut Vec<u8>)) -> Vec<u8> {
    let mut o = Vec::new();
    o.extend_from_slice(b"{\"id\":");
    o.extend_from_slice(id);
    o.extend_from_slice(b",\"ok\":true,\"value\":");
    value(&mut o);
    o.push(b'}');
    o
}

fn respond_err(id: Option<&[u8]>, code: &str) -> Vec<u8> {
    let mut o = Vec::new();
    o.extend_from_slice(b"{\"id\":");
    o.extend_from_slice(id.unwrap_or(b"null"));
    o.extend_from_slice(b",\"ok\":false,\"error\":{\"code\":\"");
    o.extend_from_slice(code.as_bytes());
    o.extend_from_slice(b"\"}}");
    o
}

// ---- dispatch -----------------------------------------------------------

fn get<'v>(fields: &'v [(Vec<u8>, Value)], key: &str) -> Option<&'v Value> {
    fields.iter().find(|(k, _)| k == key.as_bytes()).map(|(_, v)| v)
}

fn only(fields: &[(Vec<u8>, Value)], allowed: &[&str]) -> bool {
    fields.iter().all(|(k, _)| allowed.iter().any(|a| a.as_bytes() == k.as_slice()))
}

fn is_safe_id(t: &[u8]) -> bool {
    if t.is_empty() || t.len() > 16 || !t.iter().all(u8::is_ascii_digit) || (t[0] == b'0' && t.len() > 1) {
        return false;
    }
    let mut v: u64 = 0;
    for &c in t {
        v = v * 10 + (c - b'0') as u64;
    }
    v <= MAX_SAFE_INT
}

fn normalize(p: &[u8]) -> Option<Vec<u8>> {
    let absolute = p.first() == Some(&b'/');
    let mut stack: Vec<&[u8]> = Vec::new();
    for seg in p.split(|c| *c == b'/') {
        if seg.is_empty() || seg == b"." {
            continue;
        }
        if seg == b".." {
            if stack.pop().is_none() && !absolute {
                return None;
            }
        } else {
            stack.push(seg);
        }
    }
    let mut out = Vec::new();
    if absolute {
        out.push(b'/');
    } else if stack.is_empty() {
        out.push(b'.');
    }
    for (i, seg) in stack.iter().enumerate() {
        if i > 0 {
            out.push(b'/');
        }
        out.extend_from_slice(seg);
    }
    Some(out)
}

fn utf16_len(s: &[u8]) -> usize {
    s.iter().filter(|&&c| c & 0xC0 != 0x80).count() + s.iter().filter(|&&c| c >= 0xF0).count()
}

fn handle(input: &[u8]) -> Vec<u8> {
    if input.len() > MAX_INPUT {
        return respond_err(None, "too_large");
    }
    let root = match parse(input) {
        Ok(v) => v,
        Err(()) => return respond_err(None, "parse_error"),
    };
    let fields = match &root {
        Value::Obj(f) => f,
        _ => return respond_err(None, "invalid_request"),
    };
    let id: &[u8] = match get(fields, "id") {
        Some(Value::Num(t)) if is_safe_id(t) => t,
        _ => return respond_err(None, "invalid_request"),
    };
    let rid = Some(id);
    if !only(fields, &["id", "op", "args"]) {
        return respond_err(rid, "invalid_request");
    }
    let op = match get(fields, "op") {
        Some(Value::Str(s)) => s.as_slice(),
        _ => return respond_err(rid, "invalid_request"),
    };
    let args = match get(fields, "args") {
        Some(Value::Obj(a)) => a.as_slice(),
        _ => return respond_err(rid, "invalid_request"),
    };
    match op {
        b"app.version" => {
            if !args.is_empty() {
                return respond_err(rid, "invalid_args");
            }
            respond_ok(id, |o| write_str(o, b"0.1.0"))
        }
        b"path.join" => {
            if !only(args, &["parts"]) {
                return respond_err(rid, "invalid_args");
            }
            let parts = match get(args, "parts") {
                Some(Value::Arr(p)) if !p.is_empty() && p.len() <= 16 => p,
                _ => return respond_err(rid, "invalid_args"),
            };
            let mut joined = Vec::new();
            for (i, part) in parts.iter().enumerate() {
                match part {
                    Value::Str(s) if !s.is_empty() && s.len() <= 255 && !s.contains(&0) => {
                        if i > 0 {
                            joined.push(b'/');
                        }
                        joined.extend_from_slice(s);
                    }
                    _ => return respond_err(rid, "invalid_args"),
                }
            }
            match normalize(&joined) {
                Some(n) => respond_ok(id, |o| write_str(o, &n)),
                None => respond_err(rid, "invalid_args"),
            }
        }
        b"fs.readTextFile" => {
            if !only(args, &["path"]) {
                return respond_err(rid, "invalid_args");
            }
            let path = match get(args, "path") {
                Some(Value::Str(s)) if !s.is_empty() && s.len() <= 4096 && !s.contains(&0) && s[0] == b'/' => s,
                _ => return respond_err(rid, "invalid_args"),
            };
            let n = match normalize(path) {
                Some(n) => n,
                None => return respond_err(rid, "invalid_args"),
            };
            if n == b"/app/data" || n.starts_with(b"/app/data/") {
                respond_ok(id, |o| write_str(o, &n))
            } else {
                respond_err(rid, "permission_denied")
            }
        }
        b"event.emit" => {
            if !only(args, &["event", "payload"]) {
                return respond_err(rid, "invalid_args");
            }
            let ev = match get(args, "event") {
                Some(Value::Str(s))
                    if !s.is_empty()
                        && s.len() <= 64
                        && s.iter().all(|c| matches!(c, b'a'..=b'z' | b'0'..=b'9' | b':' | b'_' | b'-')) =>
                {
                    s
                }
                _ => return respond_err(rid, "invalid_args"),
            };
            let payload = match get(args, "payload") {
                Some(p) => p,
                None => return respond_err(rid, "invalid_args"),
            };
            respond_ok(id, |o| {
                o.extend_from_slice(b"{\"event\":");
                write_str(o, ev);
                o.extend_from_slice(b",\"payload\":");
                write_value(o, payload);
                o.push(b'}');
            })
        }
        b"clipboard.writeText" => {
            if !only(args, &["text"]) {
                return respond_err(rid, "invalid_args");
            }
            match get(args, "text") {
                Some(Value::Str(s)) if s.len() <= 65536 => {
                    let n = utf16_len(s);
                    respond_ok(id, |o| o.extend_from_slice(n.to_string().as_bytes()))
                }
                _ => respond_err(rid, "invalid_args"),
            }
        }
        _ => respond_err(rid, "unknown_op"),
    }
}

/// # Safety
/// `inp` must point to `len` readable bytes and `out` to `cap` writable bytes.
#[no_mangle]
pub unsafe extern "C" fn tureen_bridge_handle(inp: *const u8, len: usize, out: *mut u8, cap: usize) -> usize {
    let input = if len == 0 { &[][..] } else { std::slice::from_raw_parts(inp, len) };
    let resp = handle(input);
    if resp.len() > cap {
        return 0;
    }
    std::ptr::copy_nonoverlapping(resp.as_ptr(), out, resp.len());
    resp.len()
}
