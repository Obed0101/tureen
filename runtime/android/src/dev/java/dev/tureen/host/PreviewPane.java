package dev.tureen.host;

import android.content.Context;
import android.net.Uri;
import android.webkit.*;
import java.io.ByteArrayInputStream;
import java.util.*;
import java.util.concurrent.CompletableFuture;

// A session has its own origin and no native bridge. Never load the host
// endpoint in a browser: requests resolve exclusively against the memory pack.
final class PreviewPane extends WebView {
    private final String origin = "https://" + UUID.randomUUID() + ".localhost";
    private static final String CSP = "default-src 'none'; script-src 'self' 'unsafe-inline'; "
        + "style-src 'self' 'unsafe-inline'; img-src 'self' data:; font-src 'self'; "
        + "media-src 'self'; worker-src 'none'; child-src 'none'; base-uri 'none'; "
        + "form-action 'none'; frame-ancestors 'none'";
    private volatile Wire.Snapshot current;
    private String page;
    private long revision;
    private CompletableFuture<Void> applied;

    PreviewPane(Context context) {
        super(context);
        WebSettings s = getSettings();
        s.setAllowFileAccess(false);
        s.setAllowContentAccess(false);
        s.setBlockNetworkLoads(true);
        s.setCacheMode(WebSettings.LOAD_NO_CACHE);
        s.setJavaScriptEnabled(true);
        s.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        setWebViewClient(new WebViewClient() {
            @Override public boolean shouldOverrideUrlLoading(WebView w, WebResourceRequest req) {
                return true;
            }
            @Override public WebResourceResponse shouldInterceptRequest(WebView w, WebResourceRequest r) {
                Uri uri = r.getUrl();
                Wire.Snapshot snap = current;
                if (snap != null && "GET".equals(r.getMethod()) && uri.toString().startsWith(origin + "/")) {
                    String path = uri.getPath().substring(1);
                    int[] range = snap.files.get(path);
                    if (range != null) {
                        String ext = path.substring(path.lastIndexOf('.')+1).toLowerCase(Locale.ROOT);
                        String mime = ext.equals("js") || ext.equals("mjs") ? "application/javascript"
                            : MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext);
                        Map<String,String> headers = new HashMap<>();
                        headers.put("Content-Security-Policy", CSP);
                        headers.put("Cache-Control", "no-store");
                        headers.put("X-Content-Type-Options", "nosniff");
                        return new WebResourceResponse(mime == null ? "application/octet-stream" : mime,
                            null, 200, "OK", headers, new ByteArrayInputStream(snap.data, range[0], range[1]));
                    }
                }
                return new WebResourceResponse("text/plain", null, 403, "Denied", Collections.emptyMap(),
                    new ByteArrayInputStream(new byte[0]));
            }
            @Override public void onPageFinished(WebView view, String url) {
                if (url.equals(page)) ready(revision);
            }
            @Override public void onReceivedError(WebView w, WebResourceRequest r, WebResourceError error) {
                if (r.isForMainFrame() && applied != null) applied.completeExceptionally(new Exception("Load failed"));
            }
        });
    }

    void apply(Wire.Snapshot next, long n, boolean css, CompletableFuture<Void> ack) {
        revision = n; applied = ack; current = next;
        if (!css) {
            page = origin + "/index.html?r=" + n;
            loadUrl(page);
            return;
        }
        page = null;
        // Preserve script state for CSS edits. A promise is not an
        // evaluateJavascript result; observe completion before the visual fence.
        evaluateJavascript("(function(){window.__tureenStyleReady=null;"
            + "const links=document.querySelectorAll('link[rel~=stylesheet]');"
            + "if(!links.length||Array.from(document.querySelectorAll('style')).some(s=>s.textContent.includes('@import')))"
            + "{window.__tureenStyleReady='reload';return}Promise.all(Array.from(links,l=>"
            + "new Promise((ok,fail)=>{let t=l.cloneNode(),u=new URL(l.href);u.searchParams.set('r','" + n
            + "');t.href=u.href;t.onload=()=>{l.remove();ok()};t.onerror=fail;l.after(t)})))"
            + ".then(()=>window.__tureenStyleReady='" + n + "',()=>window.__tureenStyleReady='error')})()", v -> poll(n));
    }
    private void poll(long n) {
        if (applied == null || n != revision || applied.isDone()) return;
        evaluateJavascript("window.__tureenStyleReady", v -> {
            if (applied == null || n != revision || applied.isDone()) return;
            if (("\"" + n + "\"").equals(v)) ready(n);
            else if ("\"reload\"".equals(v)) {
                page = origin + "/index.html?r=" + n; loadUrl(page);
            }
            else if ("\"error\"".equals(v)) applied.completeExceptionally(new Exception("Style failed"));
            else postDelayed(() -> poll(n), 32);
        });
    }
    private void ready(long n) {
        if (applied == null || applied.isDone()) return;
        postVisualStateCallback(n, new VisualStateCallback() {
            @Override public void onComplete(long id) {
                if (applied != null && id == revision) applied.complete(null);
            }
        });
    }
    void closePane() {
        if (applied != null) applied.cancel(false);
        applied = null; current = null; page = null;
        stopLoading(); destroy();
    }
}
