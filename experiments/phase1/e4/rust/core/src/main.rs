//! E4 core, candidate R (Rust + wry/tao). Same behavior as the Zig core:
//! modules come from the `tureen_mods` linker section (static) or from
//! dlopen of TUREEN_MODULES. Throwaway experiment code.
#![allow(non_upper_case_globals)]
use glib::translate::ToGlibPtr;
use std::borrow::Cow;
use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::ffi::{c_char, c_void, CStr, CString};
use std::sync::atomic::{AtomicPtr, Ordering};
use tao::{
    dpi::LogicalSize,
    event::{Event, WindowEvent},
    event_loop::{ControlFlow, EventLoopBuilder},
    platform::unix::WindowExtUnix,
    window::WindowBuilder,
};
use tureen_e4_api::{Api, Handler, Module, Reply as ApiReply};
use wry::{
    http::{header::CONTENT_TYPE, Response},
    WebViewBuilder, WebViewBuilderExtUnix,
};

// Statically selected modules: linking the crate is enough, the entry lands
// in the section. `extern crate` keeps an otherwise unused crate linked.
macro_rules! link_mods {
    ($($c:ident),*) => { $( #[allow(unused_extern_crates)] extern crate $c; )* };
}
#[cfg(feature = "standard")]
link_mods!(tureen_mod_fs, tureen_mod_clipboard, tureen_mod_dialog, tureen_mod_shell, tureen_mod_notification, tureen_mod_menu);
#[cfg(feature = "full")]
link_mods!(tureen_mod_store, tureen_mod_process, tureen_mod_sql);

const HTML: &str = include_str!("index.html");

fn now_ns() -> i64 {
    let mut ts = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut ts) };
    ts.tv_sec as i64 * 1_000_000_000 + ts.tv_nsec as i64
}

// ---- registry ---------------------------------------------------------------

struct Reply {
    ok: bool,
    data: Option<Vec<u8>>,
}

thread_local! {
    static OPS: RefCell<HashMap<String, Handler>> = RefCell::new(HashMap::new());
    static MODS: RefCell<Vec<String>> = const { RefCell::new(Vec::new()) };
    static QUIT: Cell<bool> = const { Cell::new(false) };
}
static WINDOW: AtomicPtr<c_void> = AtomicPtr::new(std::ptr::null_mut());
static VBOX: AtomicPtr<c_void> = AtomicPtr::new(std::ptr::null_mut());

extern "C" fn register_op(name: *const c_char, h: Handler) {
    let name = unsafe { CStr::from_ptr(name) }.to_string_lossy().into_owned();
    OPS.with(|o| o.borrow_mut().insert(name, h));
}
extern "C" fn reply_fn(r: *mut ApiReply, ok: i32, data: *const u8, len: usize) {
    let r = unsafe { &mut *(r as *mut Reply) };
    let bytes = if len == 0 { &[][..] } else { unsafe { std::slice::from_raw_parts(data, len) } };
    r.ok = ok != 0;
    r.data = Some(bytes.to_vec());
}
extern "C" fn main_window() -> *mut c_void {
    WINDOW.load(Ordering::Acquire)
}
extern "C" fn main_box() -> *mut c_void {
    VBOX.load(Ordering::Acquire)
}

static API: Api = Api { abi: 1, register_op, reply: reply_fn, main_window, main_box };

fn init_module(m: &Module) {
    if m.abi != 1 {
        return;
    }
    (m.init)(&API);
    let name = unsafe { CStr::from_ptr(m.name) }.to_string_lossy().into_owned();
    MODS.with(|v| v.borrow_mut().push(name));
}

fn reply(r: *mut ApiReply, ok: bool, s: &[u8]) {
    reply_fn(r, ok as i32, s.as_ptr(), s.len());
}

// ---- core ops (registered through the same ABI as modules) ----------------

extern "C" fn op_modules(_: *const u8, _: usize, r: *mut ApiReply) {
    let s = MODS.with(|v| v.borrow().join(","));
    reply(r, true, s.as_bytes());
}
extern "C" fn op_ping(_: *const u8, _: usize, r: *mut ApiReply) {
    reply(r, true, b"core");
}
extern "C" fn op_ready(_: *const u8, _: usize, r: *mut ApiReply) {
    println!("READY {}", now_ns());
    reply(r, true, b"");
}
extern "C" fn op_result(p: *const u8, n: usize, r: *mut ApiReply) {
    println!("RESULT {}", tureen_e4_api::arg(p, n));
    reply(r, true, b"");
}
extern "C" fn op_done(_: *const u8, _: usize, r: *mut ApiReply) {
    QUIT.with(|q| q.set(true));
    reply(r, true, b"");
}
extern "C" fn core_init(a: *const Api) {
    let a = unsafe { &*a };
    (a.register_op)(c"core.modules".as_ptr(), op_modules);
    (a.register_op)(c"core.ping".as_ptr(), op_ping);
    (a.register_op)(c"core.ready".as_ptr(), op_ready);
    (a.register_op)(c"core.result".as_ptr(), op_result);
    (a.register_op)(c"core.done".as_ptr(), op_done);
}
tureen_e4_api::module!(tureen_module_core, "core", core_init);

extern "C" {
    static __start_tureen_mods: Module;
    static __stop_tureen_mods: Module;
}

fn init_static_modules() {
    unsafe {
        let mut p = &raw const __start_tureen_mods;
        let end = &raw const __stop_tureen_mods;
        while p < end {
            init_module(&*p);
            p = p.add(1);
        }
    }
}

fn load_dynamic_modules(list: &str) {
    let exe = std::env::current_exe().expect("exe");
    let dir = exe.parent().expect("dir").join("modules");
    for name in list.split(',').filter(|s| !s.is_empty()) {
        let path = CString::new(dir.join(format!("libtureen_{name}.so")).to_string_lossy().into_owned()).unwrap();
        let sym = CString::new(format!("tureen_module_{name}")).unwrap();
        unsafe {
            let h = libc::dlopen(path.as_ptr(), libc::RTLD_NOW | libc::RTLD_LOCAL);
            if h.is_null() {
                eprintln!("dlopen: {}", CStr::from_ptr(libc::dlerror()).to_string_lossy());
                std::process::exit(3);
            }
            let m = libc::dlsym(h, sym.as_ptr()) as *const Module;
            if m.is_null() {
                eprintln!("dlsym: {name}");
                std::process::exit(3);
            }
            init_module(&*m);
        }
    }
}

fn dispatch(msg: &str) -> (u64, bool, Vec<u8>) {
    let mut it = msg.splitn(3, '\n');
    let id = it.next().and_then(|s| s.parse().ok()).unwrap_or(0);
    let (Some(op), arg) = (it.next(), it.next().unwrap_or("")) else {
        return (id, false, b"bad_message".to_vec());
    };
    let h = OPS.with(|o| o.borrow().get(op).copied());
    let Some(h) = h else { return (id, false, b"unknown_op".to_vec()) };
    let mut rep = Reply { ok: false, data: None };
    h(arg.as_ptr(), arg.len(), &mut rep as *mut Reply as *mut ApiReply);
    match rep.data {
        Some(d) => (id, rep.ok, d),
        None => (id, false, b"no_reply".to_vec()),
    }
}

enum UserEvent {
    Msg(String),
}

fn main() {
    let t0 = now_ns();
    let event_loop = EventLoopBuilder::<UserEvent>::with_user_event().build(); // gtk_init
    let t1 = now_ns();
    init_static_modules();
    if let Ok(list) = std::env::var("TUREEN_MODULES") {
        load_dynamic_modules(&list);
    }
    let t2 = now_ns();
    let mode = std::env::var("TUREEN_BENCH").unwrap_or_else(|_| "func".into());
    if mode == "init" {
        println!("INIT {} {} {}", t1 - t0, t2 - t1, MODS.with(|v| v.borrow().len()));
        return;
    }

    let proxy = event_loop.create_proxy();
    let window = WindowBuilder::new()
        .with_title("Tureen E4")
        .with_inner_size(LogicalSize::new(800.0, 600.0))
        .build(&event_loop)
        .expect("window");
    let vbox = window.default_vbox().expect("vbox");
    let wptr: *mut gtk::ffi::GtkApplicationWindow = window.gtk_window().to_glib_none().0;
    let bptr: *mut gtk::ffi::GtkBox = vbox.to_glib_none().0;
    WINDOW.store(wptr as *mut c_void, Ordering::Release);
    VBOX.store(bptr as *mut c_void, Ordering::Release);

    let webview = WebViewBuilder::new()
        .with_custom_protocol("tureen".into(), |_id, _req| {
            Response::builder()
                .header(CONTENT_TYPE, "text/html")
                .body(Cow::Borrowed(HTML.as_bytes()))
                .expect("response")
        })
        .with_ipc_handler(move |req| {
            let _ = proxy.send_event(UserEvent::Msg(req.into_body()));
        })
        .with_url("tureen://app/index.html")
        .build_gtk(vbox)
        .expect("webview");

    event_loop.run(move |event, _, control_flow| {
        *control_flow = ControlFlow::Wait;
        match event {
            Event::UserEvent(UserEvent::Msg(m)) => {
                let (id, ok, data) = dispatch(&m);
                let v = serde_json::to_string(&String::from_utf8_lossy(&data)).unwrap();
                let _ = webview.evaluate_script(&format!("window.__reply({id},{},{v})", ok as u8));
                if QUIT.with(|q| q.get()) {
                    *control_flow = ControlFlow::Exit;
                }
            }
            Event::WindowEvent { event: WindowEvent::CloseRequested, .. } => {
                *control_flow = ControlFlow::Exit;
            }
            _ => {}
        }
    });
}
