package tureen.e8;

/** Desktop stand-in for the Kotlin Native object: same JNI symbol names. */
final class Native {
  private Native() {}

  static native String call(String msg);

  static native byte[] asset(String path);
}
