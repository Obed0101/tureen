//! process module (opt tier), Rust: std::process. A real module would
//! enforce an allowlist; omitted in this experiment.
#![allow(non_upper_case_globals)]
use tureen_e4_api::{arg, ApiCell, Api, Reply};

static A: ApiCell = ApiCell::new();

extern "C" fn ping(_: *const u8, _: usize, r: *mut Reply) {
    A.reply(r, true, b"process");
}
extern "C" fn run(p: *const u8, n: usize, r: *mut Reply) {
    let a = arg(p, n);
    let mut parts = a.split_whitespace();
    let Some(cmd) = parts.next() else { return A.reply(r, false, b"invalid_args") };
    match std::process::Command::new(cmd).args(parts).output() {
        Ok(o) => A.reply(r, o.status.success(), &o.stdout),
        Err(e) => A.reply(r, false, e.to_string().as_bytes()),
    }
}

extern "C" fn init(a: *const Api) {
    A.set(a);
    A.register(c"process.ping", ping);
    A.register(c"process.run", run);
}

tureen_e4_api::module!(tureen_module_process, "process", init);
