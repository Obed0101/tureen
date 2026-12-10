package tureen.e8

/** JNI entry points of the native core (Zig or Rust, per flavor). */
object Native {
    init {
        System.loadLibrary("tureen_core")
    }

    external fun call(msg: String): String?

    external fun asset(path: String): ByteArray?
}
