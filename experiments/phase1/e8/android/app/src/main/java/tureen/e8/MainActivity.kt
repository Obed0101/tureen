package tureen.e8

import android.app.Activity
import android.os.Bundle
import android.util.Log
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebView
import android.webkit.WebViewClient
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import java.io.ByteArrayInputStream

// Domain reserved by Android for app content (used by WebViewAssetLoader).
private const val HOST = "appassets.androidplatform.net"
private const val TAG = "TureenE8"

/** E8 host skeleton: one WebView, assets and calls served by the native core. */
class MainActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val view = WebView(this)
        view.settings.javaScriptEnabled = true
        view.settings.allowFileAccess = false
        view.settings.allowContentAccess = false
        view.webViewClient = object : WebViewClient() {
            override fun shouldInterceptRequest(
                v: WebView,
                request: WebResourceRequest,
            ): WebResourceResponse? {
                val url = request.url
                if (url.scheme != "https" || url.host != HOST) return null
                val body = Native.asset(url.path ?: "/")
                    ?: return WebResourceResponse(
                        "text/plain", "utf-8", 404, "Not Found", emptyMap(),
                        ByteArrayInputStream(ByteArray(0)),
                    )
                return WebResourceResponse(
                    "text/html", "utf-8", 200, "OK", mapOf("Cache-Control" to "no-store"),
                    ByteArrayInputStream(body),
                )
            }
        }
        if (WebViewFeature.isFeatureSupported(WebViewFeature.WEB_MESSAGE_LISTENER)) {
            WebViewCompat.addWebMessageListener(view, "tureen", setOf("https://$HOST")) { _, message, _, _, reply ->
                val data = message.data ?: return@addWebMessageListener
                if (data.startsWith("result:")) {
                    Log.i(TAG, data)
                } else {
                    reply.postMessage(Native.call(data) ?: "0E_INTERNAL")
                }
            }
        } else {
            Log.e(TAG, "result:{\"error\":\"WEB_MESSAGE_LISTENER not supported\"}")
        }
        setContentView(view)
        view.loadUrl("https://$HOST/index.html")
    }
}
