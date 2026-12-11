// Test fixture written for the Tureen migration tests (MIT).
use serde::Serialize;
use std::sync::Mutex;
use tauri::{ipc::Channel, AppHandle, Emitter, Listener, State};

#[derive(Default)]
struct Notes(Mutex<Vec<String>>);

#[derive(Serialize)]
struct Note {
    title: String,
}

/// Saves a note and returns its index.
#[tauri::command]
fn save_note(state: State<'_, Notes>, title: String, body: &str, pinned: Option<bool>) -> Result<u32, String> {
    let mut notes = state.0.lock().map_err(|e| e.to_string())?;
    notes.push(format!("{title}: {body} {}", pinned.unwrap_or(false)));
    Ok(notes.len() as u32)
}

#[tauri::command]
async fn list_notes(app: AppHandle, limit: u32) -> Vec<String> {
    app.emit("notes/listed", limit).ok();
    app.emit_to("main", "notes-changed", ()).ok();
    vec![]
}

#[tauri::command(rename_all = "snake_case")]
fn search_notes(query_text: &str, max_results: usize) -> tauri::Result<Vec<Note>> {
    let _ = (query_text, max_results);
    Ok(vec![Note { title: String::from("x") }])
}

#[tauri::command]
fn export_bytes() -> tauri::ipc::Response {
    tauri::ipc::Response::new(vec![1, 2, 3])
}

#[tauri::command]
async fn r#type(on_progress: Channel<u32>, ratio: f64, tags: Vec<String>) -> Result<(), String> {
    on_progress.send(1).map_err(|e| e.to_string())?;
    let _ = std::fs::read_to_string("notes.txt");
    let _ = (ratio, tags, 'x', b'"');
    Ok(())
}

/* Nested /* block */ comments hide this:
#[tauri::command]
fn hidden_in_comment() {}
*/
const RAW: &str = r#"#[tauri::command] fn hidden_in_string() {}"#;

#[cfg_attr(mobile, tauri::mobile_entry_point)]
pub fn run() {
    let _ = RAW;
    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .plugin(tauri_plugin_fs::init())
        .manage(Notes::default())
        .setup(|app| {
            app.listen("ready", |_| {});
            Ok(())
        })
        .register_uri_scheme_protocol("notes", |_ctx, _req| tauri::http::Response::new(Vec::new()))
        .invoke_handler(tauri::generate_handler![save_note, list_notes, search_notes, export_bytes, r#type, removed_command])
        .run(tauri::generate_context!())
        .expect("error while running tauri application");
}
