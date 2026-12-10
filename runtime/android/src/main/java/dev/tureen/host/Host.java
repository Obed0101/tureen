package dev.tureen.host;

import android.app.Activity;
import android.content.res.AssetManager;
import android.os.*;
import android.net.Uri;
import android.webkit.*;
import android.widget.TextView;
import androidx.webkit.*;
import java.io.ByteArrayInputStream;
import java.nio.charset.StandardCharsets;
import java.util.*;
import java.util.concurrent.*;

public final class Host extends Activity {
    static { System.loadLibrary("tureen_android"); }
    private static final String APP = "https://tureen.localhost";
    private static final String DEV = "http://127.0.0.1:5173";
    private static final Handler main = new Handler(Looper.getMainLooper());
    // Timers with a delay are created and cancelled on the UI thread.
    private static final android.util.LongSparseArray<Runnable> timers = new android.util.LongSparseArray<>();
    private WebView view;
    private boolean packed;
    private volatile boolean closed;
    private JavaScriptReplyProxy page;
    private native boolean start(AssetManager assets, boolean preview);
    private native void stop();
    private native void document();
    private native void message(byte[] bytes, Reply target);
    private native WebResourceResponse resource(byte[] url, byte[] method);
    private static native void dispatch(long id);

    private static String text(byte[] b) { return new String(b, StandardCharsets.UTF_8); }
    private static byte[] bytes(String s) { return s.getBytes(StandardCharsets.UTF_8); }
    private static boolean schedule(long id, long ms) {
        if (ms == 0) return main.post(() -> dispatch(id));
        Runnable timer = () -> { timers.remove(id); dispatch(id); };
        if (!main.postDelayed(timer, ms)) return false;
        timers.put(id, timer);
        return true;
    }
    private static void cancel(long id) {
        Runnable timer = timers.get(id);
        if (timer != null) { main.removeCallbacks(timer); timers.remove(id); }
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        packed = BuildConfig.FLAVOR.equals("packed");
        view = new WebView(this);
        WebSettings settings = view.getSettings();
        settings.setAllowFileAccess(false);
        settings.setAllowContentAccess(false);
        settings.setJavaScriptEnabled(true);
        settings.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        WebView.setWebContentsDebuggingEnabled(false);
        view.setWebViewClient(new WebViewClient() {
            @Override public boolean shouldOverrideUrlLoading(WebView v, WebResourceRequest r) {
                return !r.isForMainFrame() || !local(r.getUrl());
            }
            @Override public WebResourceResponse shouldInterceptRequest(WebView v, WebResourceRequest r) {
                if (closed || !local(r.getUrl())) return denied();
                if (!packed) return null;
                String url = r.getUrl().toString().substring(APP.length());
                FutureTask<WebResourceResponse> task = new FutureTask<>(() -> closed ? denied()
                    : resource(bytes("tureen://app" + url), bytes(r.getMethod())));
                if (!main.post(task)) return denied();
                try { WebResourceResponse result = task.get(10, TimeUnit.SECONDS); return result != null ? result : denied(); }
                catch (Exception e) { task.cancel(false); return denied(); }
            }
            @Override public void onPageStarted(WebView v, String url, android.graphics.Bitmap icon) {
                page = null;
                if (!closed) document();
            }
        });
        setContentView(view);
        if (!WebViewFeature.isFeatureSupported(WebViewFeature.WEB_MESSAGE_LISTENER) ||
                   !WebViewFeature.isFeatureSupported(WebViewFeature.DOCUMENT_START_SCRIPT) ||
                   !start(getAssets(), !packed)) {
            TextView error = new TextView(this);
            error.setText("Cannot start Tureen: check the asset pack and update Android System WebView.");
            setContentView(error);
        }
    }
    private boolean local(Uri uri) {
        return uri.toString().startsWith((packed ? APP : DEV) + "/");
    }
    private static WebResourceResponse denied() {
        return response(403, bytes("text/plain"), new byte[0], new byte[0]);
    }
    private static WebResourceResponse response(int status, byte[] type, byte[] fields, byte[] body) {
        Map<String,String> headers = new HashMap<>();
        for (String line : text(fields).split("\n")) {
            int i = line.indexOf(':');
            if (i > 0) headers.put(line.substring(0,i), line.substring(i+1).trim());
        }
        return new WebResourceResponse(text(type).split(";")[0], null, status, status == 200 ? "OK" : "Error",
            headers, new ByteArrayInputStream(body));
    }
    static final class Reply {
        final JavaScriptReplyProxy proxy;
        final String prefix;
        Reply(JavaScriptReplyProxy p, String n) { proxy = p; prefix = n; }
        void send(byte[] body) { proxy.postMessage(prefix + text(body)); }
    }
    private void open(byte[] url, byte[] bridge) {
        String allowed = packed ? APP : DEV;
        Set<String> origins = Collections.singleton(allowed);
        WebViewCompat.addWebMessageListener(view, "tureenAndroid", origins, (v, msg, origin, top, proxy) -> {
            if (closed || !top || !allowed.equals(origin.toString()) || msg.getType() != WebMessageCompat.TYPE_STRING) return;
            String data = msg.getData();
            if ("ready".equals(data)) { page = proxy; return; }
            if (data == null) return;
            int i = data.indexOf(':');
            if (i < 1 || i > 16 || !data.substring(0,i).matches("[0-9]+")) return;
            page = proxy;
            if (data.length() - i - 1 > (1 << 20)) {
                proxy.postMessage(data.substring(0,i+1) +
                    "{\"k\":\"result\",\"ok\":false,\"error\":{\"code\":\"E_LIMIT\",\"message\":\"message too large\"}}");
                return;
            }
            message(bytes(data.substring(i+1)), new Reply(proxy, data.substring(0,i+1)));
        });
        WebViewCompat.addDocumentStartJavaScript(view, "if (window === top) {" + text(bridge) + "\n}", origins);
        view.loadUrl(packed ? APP + text(url).substring("tureen://app".length()) : text(url));
    }
    private boolean event(byte[] json) {
        if (page == null) return false;
        page.postMessage("event:" + text(json));
        return true;
    }
    @Override public void onDestroy() {
        closed = true;
        stop();
        view.destroy();
        super.onDestroy();
    }
}
