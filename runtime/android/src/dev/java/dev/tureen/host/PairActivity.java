package dev.tureen.host;

import android.app.*;
import android.content.*;
import android.os.*;
import android.text.InputType;
import android.view.*;
import android.widget.*;
import java.io.*;
import java.net.*;
import java.util.List;
import java.util.concurrent.*;
import javax.net.ssl.*;

// Only reachable in the dev APK. Launch intents carry no offers, keys,
// project selection or authorization; all actions require the foreground UI.
public final class PairActivity extends Activity {
    private final ExecutorService io = Executors.newSingleThreadExecutor();
    private LinearLayout layout;
    private EditText input;
    private TextView status;
    private PreviewPane preview;
    private Job active;
    private boolean visible;
    private String scanResult;
    private int generation;

    private static final class Job implements Closeable {
        private Closeable listener, connection;
        private boolean stopped;
        synchronized void attach(Closeable c, boolean server) throws IOException {
            if (stopped) { c.close(); throw new IOException("Stopped"); }
            if (server) listener = c; else connection = c;
        }
        synchronized void persist(Wire.Offer o) throws Exception {
            if (stopped || now() >= o.expires) throw new IOException("Offer expired");
            PairTrust.grant(o.project, o.pin);
        }
        public synchronized void close() {
            stopped = true;
            for (Closeable c : new Closeable[]{listener, connection})
                if (c != null) try { c.close(); } catch (IOException ignored) {}
        }
    }
    private static long now() { return System.currentTimeMillis()/1000; }
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
    }
    @Override public void onStart() {
        super.onStart(); visible = true; menu("");
    }
    @Override public void onStop() {
        visible = false; cancel(); input = null; super.onStop();
    }
    @Override public void onDestroy() { io.shutdownNow(); super.onDestroy(); }

    private void cancel() {
        generation++;
        if (active != null) { active.close(); active = null; }
        if (preview != null) {
            layout.removeView(preview); preview.closePane(); preview = null;
        }
    }
    private void panel(boolean scroll) {
        layout = new LinearLayout(this); layout.setOrientation(LinearLayout.VERTICAL);
        if (scroll) {
            ScrollView scroller = new ScrollView(this); scroller.addView(layout); setContentView(scroller);
        } else setContentView(layout);
    }
    private TextView label(String text) {
        TextView v = new TextView(this); v.setText(text); layout.addView(v); return v;
    }
    private void button(String text, Runnable action) {
        Button b = new Button(this); b.setText(text); layout.addView(b);
        b.setOnClickListener(v -> action.run());
    }
    private void menu(String msg) {
        if (!visible) return;
        cancel(); panel(true); status = label(msg);
        if (Build.VERSION.SDK_INT < 29) { status.setText("Pairing requires Android 10 or later."); return; }
        input = new EditText(this); input.setSingleLine();
        input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        input.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS);
        input.setSaveEnabled(false); input.setHint("Paste a one-time offer"); layout.addView(input);
        button("Review offer", () -> { String s = input.getText().toString(); input.setText(""); review(s); });
        button("Scan QR", () -> {
            Intent scan = new Intent("com.google.zxing.client.android.SCAN");
            scan.setPackage("com.google.zxing.client.android");
            scan.putExtra("SCAN_MODE", "QR_CODE_MODE");
            scan.putExtra("SAVE_HISTORY", false);
            try { startActivityForResult(scan, 1); }
            catch (ActivityNotFoundException | SecurityException e) { status.setText("ZXing Barcode Scanner unavailable. Use paste."); }
        });
        int version = generation;
        io.execute(() -> {
            try {
                List<String> grants = PairTrust.grants();
                runOnUiThread(() -> {
                    if (!visible || version != generation) return;
                    for (String grant : grants) {
                        String[] g = grant.split(" ", 2);
                        label(g[0] + "\nHost " + g[1]);
                        button("Start static preview", () -> bindDialog(g[0], g[1]));
                        button("Forget host", () -> new AlertDialog.Builder(this)
                            .setMessage("Forget " + g[1] + " for " + g[0] + "?")
                            .setNegativeButton("Cancel", null).setPositiveButton("Forget", (d,w) ->
                                run("Removing grant", job -> { PairTrust.forget(g[0], g[1]); return "Grant removed."; }))
                            .show());
                    }
                });
            } catch (Exception e) {
                runOnUiThread(() -> { if (version == generation) status.setText("Keystore unavailable."); });
            }
        });
    }
    @Override protected void onActivityResult(int code, int result, Intent data) {
        super.onActivityResult(code, result, data);
        if (code == 1 && result == RESULT_OK && data != null)
            scanResult = data.getStringExtra("SCAN_RESULT");
    }
    @Override protected void onPostResume() {
        super.onPostResume();
        if (scanResult != null) {
            String s = scanResult; scanResult = null; review(s);
        }
    }
    private void review(String value) {
        try {
            Wire.Offer o = new Wire.Offer(value, now());
            new AlertDialog.Builder(this).setTitle("Allow static preview?")
                .setMessage(o.project + "\nHost: " + o.address + "\nSHA-256: " + o.pin)
                .setNegativeButton("Cancel", null).setPositiveButton("Trust this host", (d,w) ->
                    run("Connecting to pinned host", job -> enroll(job, o))).show();
        } catch (IOException e) { if (status != null) status.setText("Invalid or expired offer."); }
    }
    private void bindDialog(String project, String pin) {
        EditText address = new EditText(this); address.setSingleLine(); address.setText("127.0.0.1:47101");
        new AlertDialog.Builder(this).setTitle("Listen on device IPv4:port").setView(address)
            .setNegativeButton("Cancel", null).setPositiveButton("Start", (d,w) -> {
                String ep = address.getText().toString();
                run("Starting preview", job -> serve(job, project, pin, ep));
            }).show();
    }

    private interface Action { String execute(Job job) throws Exception; }
    private void run(String message, Action action) {
        if (!visible || active != null) return;
        generation++; panel(false); input = null; status = label(message);
        button("Stop", () -> menu("Stopped."));
        Job job = new Job(); active = job;
        io.execute(() -> {
            String result;
            try { result = action.execute(job); }
            catch (Exception e) { result = "Stopped: check the offer, grant, endpoint and peer."; }
            finally { job.close(); }
            String done = result;
            runOnUiThread(() -> { if (active == job) menu(done); });
        });
    }
    private void message(Job job, String text) {
        runOnUiThread(() -> { if (active == job) status.setText(text); });
    }
    private static SSLSocket tls(SSLContext ctx, Socket raw, boolean server) throws IOException {
        SSLSocket s = (SSLSocket)ctx.getSocketFactory().createSocket(raw,
            raw.getInetAddress().getHostAddress(), raw.getPort(), true);
        s.setSoTimeout(5000); PinnedPeer.handshake(s, server); return s;
    }
    private String enroll(Job job, Wire.Offer o) throws Exception {
        SSLContext ctx = PairTrust.context(o.pin);
        if (now() >= o.expires) throw new IOException();
        try (Socket raw = new Socket()) {
            job.attach(raw, false); raw.connect(Wire.address(o.address), 5000);
            try (SSLSocket s = tls(ctx, raw, false)) {
                long left = o.expires-now();
                if (left <= 0 || left > 120) throw new IOException();
                s.setSoTimeout((int)left*1000);
                message(job, "Confirm device SHA-256 on host:\n" + PairTrust.devicePin());
                Wire.enroll(new DataInputStream(s.getInputStream()), new DataOutputStream(s.getOutputStream()), o);
                job.persist(o);
                return "Paired: " + o.project;
            }
        }
    }

    private String serve(Job job, String project, String pin, String ep) throws Exception {
        if (!PairTrust.trusted(project, pin)) throw new IOException();
        InetSocketAddress local = Wire.address(ep);
        long deadline = SystemClock.elapsedRealtime() + 120000;
        try (ServerSocket listener = new ServerSocket()) {
            job.attach(listener, true); listener.bind(local, 1);
            message(job, "Waiting for " + project + " on " + ep);
            for (int tries = 0; tries < 8; tries++) {
                long remaining = deadline - SystemClock.elapsedRealtime();
                if (remaining <= 0) break;
                listener.setSoTimeout((int)remaining);
                try (Socket raw = listener.accept()) {
                    job.attach(raw, false);
                    SSLSocket peer;
                    try { peer = tls(PairTrust.context(pin), raw, true); }
                    catch (IOException denied) { continue; }
                    try (SSLSocket s = peer) {
                        listener.close(); // the selected host now owns the only connection
                        s.setSoTimeout(20000);
                        DataInputStream in = new DataInputStream(s.getInputStream());
                        return Wire.receive(in, new DataOutputStream(s.getOutputStream()), project, new Wire.Receiver() {
                            public boolean trusted() throws Exception { return PairTrust.trusted(project, pin); }
                            public void revoke() throws Exception { PairTrust.forget(project, pin); }
                            public void apply(Wire.Snapshot snap, long n, boolean css) throws Exception {
                                display(job, project, snap, n, css);
                            }
                        });
                    }
                }
            }
        }
        throw new IOException();
    }
    private void display(Job job, String project, Wire.Snapshot next, long n, boolean css) throws Exception {
        CompletableFuture<Void> ack = new CompletableFuture<>();
        runOnUiThread(() -> {
            if (active != job) { ack.cancel(false); return; }
            if (preview == null) { preview = new PreviewPane(this); layout.addView(preview,
                new LinearLayout.LayoutParams(-1, 0, 1)); }
            status.setText(project + " · revision " + n);
            preview.apply(next, n, css, ack);
        });
        ack.get(15, TimeUnit.SECONDS);
    }
}
