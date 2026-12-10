package dev.tureen.host;

import java.io.*;
import java.net.*;
import java.nio.charset.StandardCharsets;
import java.util.*;
import java.util.concurrent.TimeUnit;

final class Wire {
    static { System.loadLibrary("tureen_preview"); }
    static final int MAX = 16 << 20;
    static byte[] utf8(String s) { return s.getBytes(StandardCharsets.UTF_8); }
    static native String[] parseOffer(byte[] text, long now);
    static native boolean endpoint(byte[] text);
    static native boolean index(byte[] pack, byte[] project, Snapshot target);

    static final class Offer {
        final String project, pin, address, secret;
        final long expires;
        Offer(String text, long now) throws IOException {
            String[] fields = text == null || text.length() > 1024 ? null : parseOffer(utf8(text), now);
            if (fields == null) throw new IOException("Invalid or expired offer");
            project = fields[0]; pin = fields[1]; address = fields[2]; secret = fields[3];
            expires = Long.parseLong(fields[4]);
        }
    }

    static InetSocketAddress address(String s) throws IOException {
        if (!endpoint(utf8(s))) throw new IOException("Expected IPv4:port");
        int i = s.indexOf(':');
        return new InetSocketAddress(InetAddress.getByName(s.substring(0, i)), Integer.parseInt(s.substring(i+1)));
    }

    static final class Snapshot {
        final byte[] data;
        final Map<String,int[]> files = new HashMap<>();
        Snapshot(byte[] pack, String project) throws IOException {
            data = pack;
            if (!index(pack, utf8(project), this)) throw new IOException("Invalid static snapshot");
        }
        private boolean entry(byte[] path, int offset, int size) {
            String name = new String(path, StandardCharsets.UTF_8);
            if (!Arrays.equals(path, utf8(name))) return false;
            files.put(name, new int[]{offset, size});
            return true;
        }
        boolean stylesOnly(Snapshot prev) {
            if (prev == null || !files.keySet().equals(prev.files.keySet())) return false;
            for (String path : files.keySet()) {
                if (path.endsWith(".css")) continue;
                int[] a = files.get(path), b = prev.files.get(path);
                if (a[1] != b[1]) return false;
                for (int i = 0; i < a[1]; i++)
                    if (data[a[0]+i] != prev.data[b[0]+i]) return false;
            }
            return true;
        }
    }

    static byte[] frame(DataInputStream in, int limit) throws IOException {
        int n = in.readInt();
        if (n < 0 || n > limit || n > MAX) throw new IOException("Oversized frame");
        byte[] b = new byte[n]; in.readFully(b); return b;
    }
    static String text(DataInputStream in, int limit) throws IOException {
        return new String(frame(in, limit), StandardCharsets.US_ASCII);
    }
    static void send(DataOutputStream out, String s) throws IOException {
        byte[] b = utf8(s); out.writeInt(b.length); out.write(b); out.flush();
    }
    static void enroll(DataInputStream in, DataOutputStream out, Offer o) throws IOException {
        send(out, o.secret);
        if (!"paired".equals(text(in, 8))) throw new IOException("Pairing not confirmed");
    }
    interface Receiver {
        boolean trusted() throws Exception;
        void revoke() throws Exception;
        void apply(Snapshot snapshot, long revision, boolean stylesOnly) throws Exception;
    }
    static String receive(DataInputStream in, DataOutputStream out, String project, Receiver receiver)
            throws Exception {
        if (!project.equals(text(in, 200))) throw new IOException("Wrong project");
        Snapshot previous = null;
        long last = 0, start = System.nanoTime(), edit = start;
        while (receiver.trusted()) {
            long t = System.nanoTime();
            if (t-start >= TimeUnit.DAYS.toNanos(7) || t-edit >= TimeUnit.HOURS.toNanos(12)) break;
            String header = text(in, 20);
            if ("revoked".equals(header)) { receiver.revoke(); return "Host revoked this grant."; }
            if ("ping".equals(header)) { send(out, "pong"); continue; }
            long n = revision(header, last);
            Snapshot next = new Snapshot(frame(in, MAX), project);
            receiver.apply(next, n, next.stylesOnly(previous));
            send(out, header); last = n; previous = next; edit = System.nanoTime();
        }
        return "Session expired.";
    }
    static long revision(String s, long last) throws IOException {
        if (!s.matches("[1-9][0-9]{0,18}")) throw new IOException("Invalid revision");
        try {
            long n = Long.parseLong(s);
            if (n > last) return n;
        } catch (NumberFormatException ignored) {}
        throw new IOException("Invalid revision");
    }
}
