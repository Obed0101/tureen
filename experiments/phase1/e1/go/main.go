// E1 candidate: Go core over the C platform layer (win/tureen_pal.h),
// through cgo. On Linux the layer is pal_linux.c (WebKitGTK); on Windows it is
// win/pal_win.c (WebView2, copied in as pal_windows.c at build time). Same behavior as the other prototypes.
// Not production code.
package main

/*
#cgo linux pkg-config: webkit2gtk-4.1 gtk+-3.0 javascriptcoregtk-4.1
#cgo windows LDFLAGS: -lole32 -lshlwapi -luser32
#include <stdlib.h>
#include "tureen_pal.h"
extern int goOnMessage(char *s);
*/
import "C"

import (
	_ "embed"
	"fmt"
	"os"
	"runtime"
	"strings"
	"unsafe"
)

//go:embed index.html
var html []byte

var ramMode bool

func init() {
	// GTK and COM (single-threaded apartment) must stay on the main thread.
	runtime.LockOSThread()
}

//export goOnMessage
func goOnMessage(s *C.char) C.int {
	msg := C.GoString(s)
	switch {
	case msg == "ready":
		fmt.Printf("READY %d\n", int64(C.tureen_pal_now_ns()))
	case strings.HasPrefix(msg, "result:"):
		fmt.Printf("RESULT %s\n", msg[7:])
	case msg == "done":
		if !ramMode {
			return 1
		}
	}
	return 0
}

func main() {
	mode := os.Getenv("TUREEN_BENCH")
	if mode == "" {
		mode = "startup"
	}
	ramMode = mode == "ram"
	page := C.CBytes(html) // C memory: the page outlives any Go GC cycle
	cmode := C.CString(mode)
	defer C.free(unsafe.Pointer(cmode))
	defer C.free(page)
	os.Exit(int(C.tureen_pal_run((*C.uchar)(page), C.size_t(len(html)), cmode,
		C.tureen_on_message(C.goOnMessage))))
}
