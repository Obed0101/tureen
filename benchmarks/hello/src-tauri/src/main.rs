#[tauri::command]
fn record(message: String) {
    println!("{message}");
}

fn main() {
    tauri::Builder::default()
        .invoke_handler(tauri::generate_handler![record])
        .run(tauri::generate_context!())
        .expect("could not run hello");
}
