//! menu module (std tier), Rust: gtk-rs menu bar on the main window.
#![allow(non_upper_case_globals)]
use glib::translate::from_glib_none;
use gtk::prelude::*;
use std::cell::RefCell;
use tureen_e4_api::{arg, ApiCell, Api, Reply};

static A: ApiCell = ApiCell::new();
thread_local! {
    static BAR: RefCell<Option<gtk::MenuBar>> = const { RefCell::new(None) };
}

extern "C" fn ping(_: *const u8, _: usize, r: *mut Reply) {
    A.reply(r, true, b"menu");
}
extern "C" fn set(p: *const u8, n: usize, r: *mut Reply) {
    let bp = (A.get().main_box)();
    if bp.is_null() {
        return A.reply(r, false, b"no_window");
    }
    let vbox: gtk::Box = unsafe { from_glib_none(bp as *mut gtk::ffi::GtkBox) };
    let bar = gtk::MenuBar::new();
    let mut count = 0;
    for label in arg(p, n).split('\n').filter(|l| !l.is_empty()) {
        let item = gtk::MenuItem::with_label(label);
        item.connect_activate(|i| println!("MENU {}", i.label().map(|s| s.to_string()).unwrap_or_default()));
        bar.append(&item);
        count += 1;
    }
    vbox.pack_start(&bar, false, false, 0);
    vbox.reorder_child(&bar, 0);
    bar.show_all();
    BAR.with(|b| {
        if let Some(old) = b.borrow_mut().replace(bar) {
            unsafe { old.destroy() };
        }
    });
    A.reply(r, true, count.to_string().as_bytes());
}

extern "C" fn init(a: *const Api) {
    A.set(a);
    unsafe { gtk::set_initialized() };
    A.register(c"menu.ping", ping);
    A.register(c"menu.set", set);
}

tureen_e4_api::module!(tureen_module_menu, "menu", init);
