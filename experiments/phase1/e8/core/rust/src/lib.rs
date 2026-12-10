//! E8 core, candidate R (Rust): the JNI entry points the Android host calls.
//! Same behavior as the Zig core. Throwaway experiment code.
use jni::objects::{JObject, JString};
use jni::sys::{jbyteArray, jint, jstring, JavaVM, JNI_VERSION_1_6};
use jni::JNIEnv;
use std::ffi::c_void;
use std::ptr::null_mut;

// Copied next to this file by run.sh.
static HTML: &[u8] = include_bytes!("index.html");

fn parse_int(s: &str) -> Option<i64> {
    let digits = s.strip_prefix('-').unwrap_or(s);
    if s.len() > 18 || digits.is_empty() || !digits.bytes().all(|c| c.is_ascii_digit()) {
        return None;
    }
    s.parse().ok()
}

/// Reply for `msg` ("op arg"): "1" + result or "0" + error code.
fn reply(msg: &str) -> String {
    let (op, arg) = msg.split_once(' ').unwrap_or((msg, ""));
    match op {
        "echo" => format!("1{arg}"),
        "lang" => "1rust".into(),
        "add" => {
            let (a, b) = arg.split_once(' ').unwrap_or((arg, ""));
            match (parse_int(a), parse_int(b)) {
                (Some(x), Some(y)) => format!("1{}", x + y),
                _ => "0E_INVALID_ARGUMENT".into(),
            }
        }
        _ => "0E_UNSUPPORTED".into(),
    }
}

#[no_mangle]
pub extern "system" fn Java_tureen_e8_Native_call<'l>(
    mut env: JNIEnv<'l>,
    _this: JObject<'l>,
    msg: JString<'l>,
) -> jstring {
    let msg: String = match env.get_string(&msg) {
        Ok(s) => s.into(),
        Err(_) => return null_mut(),
    };
    env.new_string(reply(&msg)).map(|s| s.into_raw()).unwrap_or(null_mut())
}

#[no_mangle]
pub extern "system" fn Java_tureen_e8_Native_asset<'l>(
    mut env: JNIEnv<'l>,
    _this: JObject<'l>,
    path: JString<'l>,
) -> jbyteArray {
    let path: String = match env.get_string(&path) {
        Ok(s) => s.into(),
        Err(_) => return null_mut(),
    };
    if path != "/" && path != "/index.html" {
        return null_mut();
    }
    env.byte_array_from_slice(HTML).map(|a| a.into_raw()).unwrap_or(null_mut())
}

#[no_mangle]
pub extern "system" fn JNI_OnLoad(_vm: *mut JavaVM, _reserved: *mut c_void) -> jint {
    JNI_VERSION_1_6
}
