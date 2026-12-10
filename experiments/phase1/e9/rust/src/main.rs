// E9 CLI prototype, Rust. Same behaviour as ../cpp/main.cpp. Throwaway code.
// Libraries: ureq + rustls (TLS), ed25519-dalek, blake3, zstd (libzstd).
use std::io::Read;
use std::process::exit;

use ed25519_dalek::{Signature, Verifier, VerifyingKey};
use ureq::tls::{Certificate, RootCerts, TlsConfig};

const MAX_BODY: u64 = 256 << 20;

fn fail(code: i32, what: &str, err: impl std::fmt::Display) -> ! {
    eprintln!("error: {what}: {err}");
    exit(code)
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() == 2 && args[1] == "--version" {
        println!("tureen-e9 rust 0.0.0");
        return;
    }
    if args.len() != 7 || args[1] != "fetch" {
        eprintln!("usage: tureen-e9 fetch <url> <ca.pem> <pubkey-hex> <sig-hex> <out>");
        exit(64);
    }
    let pub_bytes: [u8; 32] = hex::decode(&args[4]).ok().and_then(|v| v.try_into().ok())
        .unwrap_or_else(|| fail(64, "bad arguments", "public key"));
    let sig_bytes: [u8; 64] = hex::decode(&args[5]).ok().and_then(|v| v.try_into().ok())
        .unwrap_or_else(|| fail(64, "bad arguments", "signature"));
    let pem = std::fs::read(&args[3]).unwrap_or_else(|e| fail(2, "read CA", e));
    let ca = Certificate::from_pem(&pem).unwrap_or_else(|e| fail(2, "load CA", e));
    let tls = TlsConfig::builder()
        .root_certs(RootCerts::new_with_certs(&[ca.to_owned()]))
        .build();
    let agent = ureq::Agent::config_builder().tls_config(tls).build().new_agent();
    let mut resp = agent.get(&args[2]).call().unwrap_or_else(|e| fail(4, "GET", e));
    let mut body = Vec::new();
    resp.body_mut().as_reader().take(MAX_BODY + 1).read_to_end(&mut body)
        .unwrap_or_else(|e| fail(4, "read body", e));
    if body.len() as u64 > MAX_BODY {
        fail(4, "read body", "too large");
    }
    let hash = blake3::hash(&body);
    println!("blake3 {}", hash.to_hex());
    let key = VerifyingKey::from_bytes(&pub_bytes).unwrap_or_else(|e| fail(3, "public key", e));
    key.verify(hash.as_bytes(), &Signature::from_bytes(&sig_bytes))
        .unwrap_or_else(|e| fail(3, "signature verification failed", e));
    let mut dec = zstd::stream::read::Decoder::new(&body[..]).unwrap_or_else(|e| fail(5, "zstd", e));
    dec.window_log_max(27).unwrap_or_else(|e| fail(5, "zstd", e));
    let mut plain = Vec::new();
    dec.read_to_end(&mut plain).unwrap_or_else(|e| fail(5, "zstd", e));
    std::fs::write(&args[6], &plain).unwrap_or_else(|e| fail(5, "write output", e));
    println!("size {}", plain.len());
}
