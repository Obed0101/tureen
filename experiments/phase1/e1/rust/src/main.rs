//! E1 candidate R (Rust + wry/tao). Same behavior as the C and Zig
//! prototypes. Not production code.
use std::borrow::Cow;
use tao::{
    dpi::LogicalSize,
    event::{Event, WindowEvent},
    event_loop::{ControlFlow, EventLoopBuilder},
    window::WindowBuilder,
};
use wry::{
    http::{header::CONTENT_TYPE, Response},
    WebViewBuilder,
};
#[cfg(target_os = "linux")]
use tao::platform::unix::WindowExtUnix;
#[cfg(target_os = "linux")]
use wry::WebViewBuilderExtUnix;

const HTML: &str = include_str!("index.html");

enum UserEvent {
    Msg(String),
}

#[cfg(unix)]
fn now_ns() -> i64 {
    let mut ts = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut ts) };
    ts.tv_sec as i64 * 1_000_000_000 + ts.tv_nsec as i64
}

#[cfg(windows)]
fn now_ns() -> i64 {
    #[link(name = "kernel32")]
    extern "system" {
        fn QueryPerformanceCounter(c: *mut i64) -> i32;
        fn QueryPerformanceFrequency(f: *mut i64) -> i32;
    }
    let (mut c, mut f) = (0i64, 0i64);
    unsafe {
        QueryPerformanceCounter(&mut c);
        QueryPerformanceFrequency(&mut f);
    }
    (c as f64 * 1e9 / f as f64) as i64
}

// wry maps custom protocols to http://<scheme>.<host> on Windows.
#[cfg(windows)]
const BASE: &str = "http://tureen.app";
#[cfg(not(windows))]
const BASE: &str = "tureen://app";

fn main() {
    let mode = std::env::var("TUREEN_BENCH").unwrap_or_else(|_| "startup".into());
    let ram = mode == "ram";

    let event_loop = EventLoopBuilder::<UserEvent>::with_user_event().build();
    let proxy = event_loop.create_proxy();
    let window = WindowBuilder::new()
        .with_title("Tureen E1")
        .with_inner_size(LogicalSize::new(800.0, 600.0))
        .build(&event_loop)
        .expect("window");

    let builder = WebViewBuilder::new()
        .with_custom_protocol("tureen".into(), |_id, _req| {
            Response::builder()
                .header(CONTENT_TYPE, "text/html")
                .body(Cow::Borrowed(HTML.as_bytes()))
                .expect("response")
        })
        .with_ipc_handler(move |req| {
            let _ = proxy.send_event(UserEvent::Msg(req.into_body()));
        })
        .with_url(format!("{BASE}/index.html?mode={mode}"));

    #[cfg(target_os = "linux")]
    let webview = builder
        .build_gtk(window.default_vbox().expect("vbox"))
        .expect("webview");
    #[cfg(not(target_os = "linux"))]
    let webview = builder.build(&window).expect("webview");

    event_loop.run(move |event, _, control_flow| {
        *control_flow = ControlFlow::Wait;
        match event {
            Event::UserEvent(UserEvent::Msg(m)) => {
                if m == "ready" {
                    println!("READY {}", now_ns());
                } else if let Some(r) = m.strip_prefix("result:") {
                    println!("RESULT {r}");
                }
                let _ = webview.evaluate_script("window.__resolve('ok')");
                if m == "done" && !ram {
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
