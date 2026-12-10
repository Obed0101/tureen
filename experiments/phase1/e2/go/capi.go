// C-ABI entry point (cgo), so the shared replay tool can call the Go bridge.
// Built with -buildmode=c-archive. This is the only file that uses cgo.
package main

/*
#include <stddef.h>
#include <stdint.h>
*/
import "C"

import "unsafe"

//export tureen_bridge_handle
func tureen_bridge_handle(in *C.uint8_t, n C.size_t, out *C.uint8_t, cap C.size_t) C.size_t {
	var input []byte
	if n > 0 {
		input = unsafe.Slice((*byte)(unsafe.Pointer(in)), int(n))
	}
	resp := handle(input)
	if len(resp) > int(cap) {
		return 0
	}
	if len(resp) > 0 {
		copy(unsafe.Slice((*byte)(unsafe.Pointer(out)), int(cap)), resp)
	}
	return C.size_t(len(resp))
}

func main() {}
