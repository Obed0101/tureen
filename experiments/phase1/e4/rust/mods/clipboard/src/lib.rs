//! clipboard module (std tier), Rust: gtk-rs clipboard, text only.
#![allow(non_upper_case_globals)]
use tureen_e4_api::{arg, ApiCell, Api, Reply};

static A: ApiCell = ApiCell::new();

fn clipboard() -> gtk::Clipboard {
    gtk::Clipboard::get(&gdk::SELECTION_CLIPBOARD)
}
extern "C" fn ping(_: *const u8, _: usize, r: *mut Reply) {
    A.reply(r, true, b"clipboard");
}
extern "C" fn write_text(p: *const u8, n: usize, r: *mut Reply) {
    if n > 1 << 20 {
        return A.reply(r, false, b"too_large");
    }
    clipboard().set_text(&arg(p, n));
    A.reply(r, true, b"");
}
extern "C" fn read_text(_: *const u8, _: usize, r: *mut Reply) {
    let t = clipboard().wait_for_text();
    A.reply(r, true, t.as_deref().unwrap_or("").as_bytes());
}

extern "C" fn init(a: *const Api) {
    A.set(a);
    // gtk-rs keeps its own "initialized" flag per crate copy; a module built
    // as a separate shared library has its own copy and must set it.
    unsafe { gtk::set_initialized() };
    A.register(c"clipboard.ping", ping);
    A.register(c"clipboard.writeText", write_text);
    A.register(c"clipboard.readText", read_text);
}

tureen_e4_api::module!(tureen_module_clipboard, "clipboard", init);
