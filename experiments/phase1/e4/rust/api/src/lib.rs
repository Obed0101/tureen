//! E4 module ABI (see ../../API.md), Rust side. Throwaway experiment code.
use std::ffi::c_char;

#[repr(C)]
pub struct Reply {
    _private: [u8; 0],
}

pub type Handler = extern "C" fn(arg: *const u8, len: usize, r: *mut Reply);

#[repr(C)]
pub struct Api {
    pub abi: u32,
    pub register_op: extern "C" fn(name: *const c_char, h: Handler),
    pub reply: extern "C" fn(r: *mut Reply, ok: i32, data: *const u8, len: usize),
    pub main_window: extern "C" fn() -> *mut std::ffi::c_void,
    pub main_box: extern "C" fn() -> *mut std::ffi::c_void,
}

#[repr(C)]
pub struct Module {
    pub abi: u32,
    pub name: *const c_char,
    pub init: extern "C" fn(api: *const Api),
}

// Module entries are immutable statics placed in a linker section.
unsafe impl Sync for Module {}

/// The API pointer a module received in `init` (one per module copy).
pub struct ApiCell(std::sync::atomic::AtomicPtr<Api>);

impl ApiCell {
    pub const fn new() -> Self {
        Self(std::sync::atomic::AtomicPtr::new(std::ptr::null_mut()))
    }
    pub fn set(&self, a: *const Api) {
        self.0.store(a as *mut Api, std::sync::atomic::Ordering::Release);
    }
    pub fn get(&self) -> &'static Api {
        unsafe { &*self.0.load(std::sync::atomic::Ordering::Acquire) }
    }
    pub fn register(&self, name: &'static std::ffi::CStr, h: Handler) {
        (self.get().register_op)(name.as_ptr(), h)
    }
    pub fn reply(&self, r: *mut Reply, ok: bool, data: &[u8]) {
        (self.get().reply)(r, ok as i32, data.as_ptr(), data.len())
    }
    pub fn reply_result<E: std::fmt::Display>(&self, r: *mut Reply, res: Result<String, E>) {
        match res {
            Ok(v) => self.reply(r, true, v.as_bytes()),
            Err(e) => self.reply(r, false, e.to_string().as_bytes()),
        }
    }
}

/// Borrow the argument bytes as text (lossy for invalid UTF-8).
pub fn arg<'a>(p: *const u8, len: usize) -> std::borrow::Cow<'a, str> {
    let bytes = if len == 0 { &[][..] } else { unsafe { std::slice::from_raw_parts(p, len) } };
    String::from_utf8_lossy(bytes)
}

/// Split "a\nb" into its two parts.
pub fn split2(s: &str) -> Option<(&str, &str)> {
    s.split_once('\n')
}

/// Define a module entry: `module!(fs, "fs", init);`
#[macro_export]
macro_rules! module {
    ($sym:ident, $name:literal, $init:path) => {
        #[no_mangle]
        #[used]
        #[link_section = "tureen_mods"]
        pub static $sym: $crate::Module = $crate::Module {
            abi: 1,
            name: concat!($name, "\0").as_ptr() as *const ::std::ffi::c_char,
            init: $init,
        };
    };
}
