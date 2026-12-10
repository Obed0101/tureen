//! dialog module (std tier), Rust: gtk-rs native file chooser and message
//! dialog. Modal, so the functional test only pings it.
#![allow(non_upper_case_globals)]
use glib::translate::from_glib_none;
use gtk::prelude::*;
use tureen_e4_api::{arg, ApiCell, Api, Reply};

static A: ApiCell = ApiCell::new();

fn parent() -> Option<gtk::Window> {
    let p = (A.get().main_window)();
    if p.is_null() {
        None
    } else {
        Some(unsafe { from_glib_none(p as *mut gtk::ffi::GtkWindow) })
    }
}
extern "C" fn ping(_: *const u8, _: usize, r: *mut Reply) {
    A.reply(r, true, b"dialog");
}
fn chooser(p: *const u8, n: usize, r: *mut Reply, action: gtk::FileChooserAction, accept: &str) {
    let parent = parent();
    let d = gtk::FileChooserNative::new(Some(arg(p, n).as_ref()), parent.as_ref(), action, Some(accept), Some("_Cancel"));
    let path = if d.run() == gtk::ResponseType::Accept { d.filename() } else { None };
    let s = path.map(|p| p.to_string_lossy().into_owned()).unwrap_or_default();
    A.reply(r, true, s.as_bytes());
}
extern "C" fn open(p: *const u8, n: usize, r: *mut Reply) {
    chooser(p, n, r, gtk::FileChooserAction::Open, "_Open");
}
extern "C" fn save(p: *const u8, n: usize, r: *mut Reply) {
    chooser(p, n, r, gtk::FileChooserAction::Save, "_Save");
}
fn message(p: *const u8, n: usize, r: *mut Reply, kind: gtk::MessageType, buttons: gtk::ButtonsType) {
    let parent = parent();
    let d = gtk::MessageDialog::new(parent.as_ref(), gtk::DialogFlags::MODAL, kind, buttons, &arg(p, n));
    let res = d.run();
    d.close();
    A.reply(r, true, if res == gtk::ResponseType::Ok { &b"ok"[..] } else { &b"cancel"[..] });
}
extern "C" fn info(p: *const u8, n: usize, r: *mut Reply) {
    message(p, n, r, gtk::MessageType::Info, gtk::ButtonsType::Ok);
}
extern "C" fn confirm(p: *const u8, n: usize, r: *mut Reply) {
    message(p, n, r, gtk::MessageType::Question, gtk::ButtonsType::OkCancel);
}

extern "C" fn init(a: *const Api) {
    A.set(a);
    unsafe { gtk::set_initialized() };
    A.register(c"dialog.ping", ping);
    A.register(c"dialog.open", open);
    A.register(c"dialog.save", save);
    A.register(c"dialog.message", info);
    A.register(c"dialog.confirm", confirm);
}

tureen_e4_api::module!(tureen_module_dialog, "dialog", init);
