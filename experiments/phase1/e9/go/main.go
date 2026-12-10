// E9 CLI prototype, Go. Same behaviour as ../cpp/main.cpp. Throwaway code.
// Libraries: Go standard library (TLS, Ed25519, HTTP), zeebo/blake3,
// klauspost/compress/zstd.
package main

import (
	"crypto/ed25519"
	"crypto/tls"
	"crypto/x509"
	"encoding/hex"
	"fmt"
	"io"
	"net/http"
	"os"

	"github.com/klauspost/compress/zstd"
	"github.com/zeebo/blake3"
)

const maxBody = 256 << 20

func fail(code int, what string, err error) {
	fmt.Fprintf(os.Stderr, "error: %s: %v\n", what, err)
	os.Exit(code)
}

func main() {
	if len(os.Args) == 2 && os.Args[1] == "--version" {
		fmt.Println("tureen-e9 go 0.0.0")
		return
	}
	if len(os.Args) != 7 || os.Args[1] != "fetch" {
		fmt.Fprintln(os.Stderr, "usage: tureen-e9 fetch <url> <ca.pem> <pubkey-hex> <sig-hex> <out>")
		os.Exit(64)
	}
	url, caFile, out := os.Args[2], os.Args[3], os.Args[6]
	pub, err1 := hex.DecodeString(os.Args[4])
	sig, err2 := hex.DecodeString(os.Args[5])
	if err1 != nil || err2 != nil || len(pub) != ed25519.PublicKeySize {
		fail(64, "bad arguments", nil)
	}
	pem, err := os.ReadFile(caFile)
	if err != nil {
		fail(2, "read CA", err)
	}
	pool := x509.NewCertPool()
	if !pool.AppendCertsFromPEM(pem) {
		fail(2, "load CA", nil)
	}
	client := &http.Client{Transport: &http.Transport{
		TLSClientConfig: &tls.Config{RootCAs: pool, MinVersion: tls.VersionTLS13},
	}}
	resp, err := client.Get(url)
	if err != nil {
		fail(4, "GET", err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != 200 {
		fail(4, "HTTP status", fmt.Errorf("%d", resp.StatusCode))
	}
	body, err := io.ReadAll(io.LimitReader(resp.Body, maxBody+1))
	if err != nil || len(body) > maxBody {
		fail(4, "read body", err)
	}
	sum := blake3.Sum256(body)
	fmt.Printf("blake3 %x\n", sum)
	if !ed25519.Verify(ed25519.PublicKey(pub), sum[:], sig) {
		fail(3, "signature verification failed", nil)
	}
	dec, err := zstd.NewReader(nil, zstd.WithDecoderMaxWindow(128<<20))
	if err != nil {
		fail(5, "zstd", err)
	}
	defer dec.Close()
	plain, err := dec.DecodeAll(body, nil)
	if err != nil {
		fail(5, "zstd", err)
	}
	if err := os.WriteFile(out, plain, 0o644); err != nil {
		fail(5, "write output", err)
	}
	fmt.Printf("size %d\n", len(plain))
}
