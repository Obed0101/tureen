//! shell module (std tier), Rust: gio default handler. Not exercised by
//! the functional test (it would launch an application).
#![allow(non_upper_case_globals)]
use tureen_e4_api::{arg, ApiCell, Api, Reply};

static A: ApiCell = ApiCell::new();

extern "C" fn ping(_: *const u8, _: usize, r: *mut Reply) {
    A.reply(r, true, b"shell");
}
extern "C" fn open(p: *const u8, n: usize, r: *mut Reply) {
    let target = arg(p, n);
    let uri = if target.starts_with('/') {
        match glib_uri(&target) {
            Ok(u) => u,
            Err(e) => return A.reply(r, false, e.to_string().as_bytes()),
        }
    } else {
        target.into_owned()
    };
    let res = gio::AppInfo::launch_default_for_uri(&uri, None::<&gio::AppLaunchContext>);
    A.reply_result(r, res.map(|_| String::new()));
}
fn glib_uri(path: &str) -> Result<String, gio::glib::Error> {
    gio::glib::filename_to_uri(path, None).map(|u| u.to_string())
}

extern "C" fn init(a: *const Api) {
    A.set(a);
    A.register(c"shell.ping", ping);
    A.register(c"shell.open", open);
}

tureen_e4_api::module!(tureen_module_shell, "shell", init);
