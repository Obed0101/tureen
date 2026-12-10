//! store module (opt tier), Rust: key-value store on a glib::KeyFile.
#![allow(non_upper_case_globals)]
use tureen_e4_api::{arg, split2, ApiCell, Api, Reply};

static A: ApiCell = ApiCell::new();
thread_local! {
    static KF: glib::KeyFile = glib::KeyFile::new();
}

extern "C" fn ping(_: *const u8, _: usize, r: *mut Reply) {
    A.reply(r, true, b"store");
}
extern "C" fn set(p: *const u8, n: usize, r: *mut Reply) {
    let a = arg(p, n);
    let Some((k, v)) = split2(&a) else { return A.reply(r, false, b"invalid_args") };
    KF.with(|kf| kf.set_string("store", k, v));
    A.reply(r, true, b"");
}
extern "C" fn get(p: *const u8, n: usize, r: *mut Reply) {
    let res = KF.with(|kf| kf.string("store", &arg(p, n)).map(|s| s.to_string()));
    A.reply_result(r, res);
}
extern "C" fn delete(p: *const u8, n: usize, r: *mut Reply) {
    let res = KF.with(|kf| kf.remove_key("store", &arg(p, n)).map(|_| String::new()));
    A.reply_result(r, res);
}
extern "C" fn save(p: *const u8, n: usize, r: *mut Reply) {
    let res = KF.with(|kf| kf.save_to_file(&*arg(p, n)).map(|_| String::new()));
    A.reply_result(r, res);
}
extern "C" fn load(p: *const u8, n: usize, r: *mut Reply) {
    let res = KF.with(|kf| kf.load_from_file(&*arg(p, n), glib::KeyFileFlags::NONE).map(|_| String::new()));
    A.reply_result(r, res);
}

extern "C" fn init(a: *const Api) {
    A.set(a);
    A.register(c"store.ping", ping);
    A.register(c"store.set", set);
    A.register(c"store.get", get);
    A.register(c"store.delete", delete);
    A.register(c"store.save", save);
    A.register(c"store.load", load);
}

tureen_e4_api::module!(tureen_module_store, "store", init);
