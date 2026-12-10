package tureen.e8;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;

/** Checks a core's JNI glue on a desktop JVM. Args: library path, page path. */
public final class Test {
  public static void main(String[] args) throws Exception {
    System.load(args[0]);
    byte[] html = Files.readAllBytes(Path.of(args[1]));
    Map<String, Object> r = new LinkedHashMap<>();
    r.put("lang", Native.call("lang"));
    r.put("echo_ok", "1hello world".equals(Native.call("echo hello world")));
    String uni = "ñ€😀\u0000end";
    r.put("echo_unicode_nul_ok", ("1" + uni).equals(Native.call("echo " + uni)));
    r.put("add", Native.call("add 2 -7"));
    r.put("add_bad", Native.call("add 2 x"));
    r.put("add_overlong", Native.call("add 1234567890123456789 1"));
    r.put("unknown", Native.call("nope 1"));
    r.put("empty", Native.call(""));
    String big = "x".repeat(65536);
    r.put("echo_64k_ok", ("1" + big).equals(Native.call("echo " + big)));
    r.put("asset_ok", Arrays.equals(html, Native.asset("/index.html")));
    r.put("asset_root_ok", Arrays.equals(html, Native.asset("/")));
    r.put("asset_missing_null", Native.asset("/nope") == null);

    for (int i = 0; i < 50_000; i++) Native.call("echo w");
    int n = 500_000;
    long t0 = System.nanoTime();
    for (int i = 0; i < n; i++) if (Native.call("echo x").length() != 2) throw new AssertionError();
    r.put("call_ns", Math.round((System.nanoTime() - t0) / (double) n));
    t0 = System.nanoTime();
    for (int i = 0; i < n; i++) if (Native.call("add 40 2").length() != 3) throw new AssertionError();
    r.put("add_ns", Math.round((System.nanoTime() - t0) / (double) n));
    for (int i = 0; i < 2_000; i++) Native.asset("/index.html");
    t0 = System.nanoTime();
    for (int i = 0; i < 20_000; i++) Native.asset("/index.html");
    r.put("asset_ns", Math.round((System.nanoTime() - t0) / 20_000.0));

    ExecutorService ex = Executors.newFixedThreadPool(4);
    List<Future<Integer>> fs = new ArrayList<>();
    for (int t = 0; t < 4; t++) {
      final int tt = t;
      fs.add(ex.submit(() -> {
        int bad = 0;
        for (int i = 0; i < 50_000; i++) {
          String m = "t" + tt + "-" + i;
          if (!("1" + m).equals(Native.call("echo " + m))) bad++;
        }
        return bad;
      }));
    }
    int bad = 0;
    for (Future<Integer> f : fs) bad += f.get();
    ex.shutdown();
    r.put("threaded_calls", 200_000);
    r.put("threaded_bad", bad);

    StringBuilder sb = new StringBuilder("{");
    for (Map.Entry<String, Object> e : r.entrySet()) {
      if (sb.length() > 1) sb.append(", ");
      sb.append('"').append(e.getKey()).append("\": ");
      Object v = e.getValue();
      if (v instanceof String s) sb.append('"').append(s).append('"');
      else sb.append(v);
    }
    System.out.println(sb.append('}'));
  }
}
