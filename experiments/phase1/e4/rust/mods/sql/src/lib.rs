//! sql module (opt tier), Rust: rusqlite with bundled SQLite.
#![allow(non_upper_case_globals)]
use rusqlite::types::ValueRef;
use std::cell::RefCell;
use tureen_e4_api::{arg, ApiCell, Api, Reply};

static A: ApiCell = ApiCell::new();
thread_local! {
    static DB: RefCell<Option<rusqlite::Connection>> = const { RefCell::new(None) };
}

extern "C" fn ping(_: *const u8, _: usize, r: *mut Reply) {
    A.reply(r, true, b"sql");
}
extern "C" fn version(_: *const u8, _: usize, r: *mut Reply) {
    A.reply(r, true, rusqlite::version().as_bytes());
}
// Runs one statement; replies with the first column of the first row ("" if none).
extern "C" fn exec(p: *const u8, n: usize, r: *mut Reply) {
    if n > 1 << 20 {
        return A.reply(r, false, b"too_large");
    }
    let sql = arg(p, n);
    let res = DB.with(|db| -> rusqlite::Result<String> {
        let mut db = db.borrow_mut();
        if db.is_none() {
            *db = Some(rusqlite::Connection::open_in_memory()?);
        }
        let conn = db.as_ref().unwrap();
        let mut stmt = conn.prepare(&sql)?;
        let cols = stmt.column_count();
        let mut rows = stmt.raw_query();
        match rows.next()? {
            Some(row) if cols > 0 => Ok(match row.get_ref(0)? {
                ValueRef::Null => String::new(),
                ValueRef::Integer(i) => i.to_string(),
                ValueRef::Real(f) => f.to_string(),
                ValueRef::Text(t) | ValueRef::Blob(t) => String::from_utf8_lossy(t).into_owned(),
            }),
            _ => Ok(String::new()),
        }
    });
    A.reply_result(r, res);
}

extern "C" fn init(a: *const Api) {
    A.set(a);
    A.register(c"sql.ping", ping);
    A.register(c"sql.version", version);
    A.register(c"sql.exec", exec);
}

tureen_e4_api::module!(tureen_module_sql, "sql", init);
