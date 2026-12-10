//! notification module (std tier), Rust: freedesktop Notify over D-Bus with
//! gio. Not exercised by the functional test (no session bus on the builder).
#![allow(non_upper_case_globals)]
use glib::ToVariant;
use tureen_e4_api::{arg, split2, ApiCell, Api, Reply};

static A: ApiCell = ApiCell::new();

extern "C" fn ping(_: *const u8, _: usize, r: *mut Reply) {
    A.reply(r, true, b"notification");
}
extern "C" fn show(p: *const u8, n: usize, r: *mut Reply) {
    let a = arg(p, n);
    let Some((title, body)) = split2(&a) else { return A.reply(r, false, b"invalid_args") };
    A.reply_result(r, notify(title, body));
}
fn notify(title: &str, body: &str) -> Result<String, glib::Error> {
    let bus = gio::bus_get_sync(gio::BusType::Session, None::<&gio::Cancellable>)?;
    let params = glib::Variant::tuple_from_iter([
        "tureen-e4".to_variant(),
        0u32.to_variant(),
        "".to_variant(),
        title.to_variant(),
        body.to_variant(),
        Vec::<String>::new().to_variant(),
        glib::VariantDict::new(None).end(),
        (-1i32).to_variant(),
    ]);
    let res = bus.call_sync(
        Some("org.freedesktop.Notifications"),
        "/org/freedesktop/Notifications",
        "org.freedesktop.Notifications",
        "Notify",
        Some(&params),
        None,
        gio::DBusCallFlags::NONE,
        5000,
        None::<&gio::Cancellable>,
    )?;
    let id = res.child_value(0).get::<u32>().unwrap_or(0);
    Ok(id.to_string())
}

extern "C" fn init(a: *const Api) {
    A.set(a);
    A.register(c"notification.ping", ping);
    A.register(c"notification.show", show);
}

tureen_e4_api::module!(tureen_module_notification, "notification", init);
