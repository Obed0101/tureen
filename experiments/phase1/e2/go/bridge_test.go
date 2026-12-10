// Native Go fuzzing (go test -fuzz). Same checks as ../harness.c: every
// input gets a non-empty response that starts with {"id":.
package main

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"
)

func FuzzHandle(f *testing.F) {
	seeds, _ := filepath.Glob("../seeds/*")
	for _, s := range seeds {
		b, err := os.ReadFile(s)
		if err != nil {
			f.Fatal(err)
		}
		f.Add(b)
	}
	f.Fuzz(func(t *testing.T, in []byte) {
		if len(in) > 65536 {
			return
		}
		out := handle(in)
		if len(out) == 0 || len(out) > len(in)*8+1024 || !bytes.HasPrefix(out, []byte(`{"id":`)) {
			t.Fatalf("bad response %q", out)
		}
	})
}
