# Android WebView message transport

Status: proposed for the Android host.

Android requires a frame-authenticated transport for [IPC](../core/IPC.md).
The platform JavaScript interface does not identify the caller's frame.
A post-load message port cannot supply the bridge before app scripts run.

Use the Apache-2.0 AndroidX WebKit library for document-start injection,
an exact origin rule and a document-bound reply proxy. Require both
features at startup rather than weakening the origin check on older
WebView providers. Keep operation definitions and policy decisions in
the existing C++ runtime. Use Gradle only to resolve the Java libraries
and build the APK, not to compile the core.

This adds DEX and transitive library bytes, not a browser engine.
Incremental APK size and minimum compatible WebView version are
**UNVERIFIED**. The implementation tests feature support instead of
inferring it from the Android API level.
