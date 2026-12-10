//! fs module (std tier), Rust: std::fs. Throwaway experiment code.
#![allow(non_upper_case_globals)]
use tureen_e4_api::{arg, split2, ApiCell, Api, Reply};

static A: ApiCell = ApiCell::new();

extern "C" fn ping(_: *const u8, _: usize, r: *mut Reply) {
    A.reply(r, true, b"fs");
}
extern "C" fn read_text_file(p: *const u8, n: usize, r: *mut Reply) {
    A.reply_result(r, std::fs::read_to_string(&*arg(p, n)));
}
extern "C" fn write_text_file(p: *const u8, n: usize, r: *mut Reply) {
    let a = arg(p, n);
    let Some((path, text)) = split2(&a) else { return A.reply(r, false, b"invalid_args") };
    A.reply_result(r, std::fs::write(path, text).map(|_| String::new()));
}
extern "C" fn stat(p: *const u8, n: usize, r: *mut Reply) {
    A.reply_result(r, std::fs::metadata(&*arg(p, n)).map(|m| m.len().to_string()));
}
extern "C" fn read_dir(p: *const u8, n: usize, r: *mut Reply) {
    let res = std::fs::read_dir(&*arg(p, n)).map(|it| {
        it.filter_map(|e| e.ok().map(|e| e.file_name().to_string_lossy().into_owned()))
            .collect::<Vec<_>>()
            .join("\n")
    });
    A.reply_result(r, res);
}
extern "C" fn remove(p: *const u8, n: usize, r: *mut Reply) {
    A.reply_result(r, std::fs::remove_file(&*arg(p, n)).map(|_| String::new()));
}
extern "C" fn rename(p: *const u8, n: usize, r: *mut Reply) {
    let a = arg(p, n);
    let Some((from, to)) = split2(&a) else { return A.reply(r, false, b"invalid_args") };
    A.reply_result(r, std::fs::rename(from, to).map(|_| String::new()));
}
extern "C" fn mkdir(p: *const u8, n: usize, r: *mut Reply) {
    A.reply_result(r, std::fs::create_dir_all(&*arg(p, n)).map(|_| String::new()));
}

extern "C" fn init(a: *const Api) {
    A.set(a);
    A.register(c"fs.ping", ping);
    A.register(c"fs.readTextFile", read_text_file);
    A.register(c"fs.writeTextFile", write_text_file);
    A.register(c"fs.stat", stat);
    A.register(c"fs.readDir", read_dir);
    A.register(c"fs.remove", remove);
    A.register(c"fs.rename", rename);
    A.register(c"fs.mkdir", mkdir);
}

tureen_e4_api::module!(tureen_module_fs, "fs", init);
