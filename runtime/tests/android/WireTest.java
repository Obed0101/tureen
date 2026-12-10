package dev.tureen.host;

import java.io.*;
import java.nio.*;
import java.util.*;

public final class WireTest {
    static void check(boolean yes) { if (!yes) throw new AssertionError(); }
    interface Try { void run() throws Exception; }
    static void rejects(Try action) throws Exception {
        try { action.run(); throw new AssertionError("Unexpected success"); } catch (IOException expected) {}
    }
    static byte[] pack(char css, char html, int encoding) {
        ByteBuffer b = ByteBuffer.allocate(256).order(ByteOrder.LITTLE_ENDIAN);
        b.put(Wire.utf8("TUREENPK")).putInt(1).putInt(2).putInt(3).put(Wire.utf8("app"));
        int off = 0;
        for (String path : new String[]{"a.css", "index.html"}) {
            b.putShort((short)path.length()).put(Wire.utf8(path)).put((byte)encoding);
            b.putLong(off++).putLong(1).putLong(1).put(new byte[32]);
        }
        b.put((byte)css).put((byte)html);
        return Arrays.copyOf(b.array(), b.position());
    }
    static DataInputStream frames(Object... messages) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        DataOutputStream out = new DataOutputStream(bytes);
        for (Object m : messages) {
            byte[] b = m instanceof String ? Wire.utf8((String)m) : (byte[])m;
            out.writeInt(b.length); out.write(b);
        }
        return new DataInputStream(new ByteArrayInputStream(bytes.toByteArray()));
    }
    static class Receiver implements Wire.Receiver {
        boolean grant = true, fail;
        long last;
        public boolean trusted() { return grant; }
        public void revoke() { grant = false; }
        public void apply(Wire.Snapshot s, long n, boolean css) throws IOException {
            check(n > last && (last != 0) == css); last = n;
            if (fail) throw new IOException();
        }
    }
    public static void main(String[] args) throws Exception {
        String offer = "{\"project\":\"app\",\"pin\":\"" + "a".repeat(64) + "\",\"secret\":\"" + "b".repeat(32)
            + "\",\"v\":1,\"expires\":200,\"address\":\"127.0.0.1:1234\"}";
        check(new Wire.Offer(offer, 80).address.equals("127.0.0.1:1234"));
        for (String bad : new String[]{offer.replace("\"v\":1", "\"v\":1,\"v\":1"), offer.replace("\"pin\"", "\"other\""),
            offer.replace("127.0.0.1", "localhost"), offer.replace("app", "../app"), offer + "x"})
            rejects(() -> new Wire.Offer(bad, 80));
        rejects(() -> new Wire.Offer(offer, 79)); rejects(() -> new Wire.Offer(offer, 200));
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        Wire.send(new DataOutputStream(out), "paired");
        check(Arrays.equals(out.toByteArray(), new byte[]{0,0,0,6,'p','a','i','r','e','d'}));
        check(Wire.text(new DataInputStream(new ByteArrayInputStream(out.toByteArray())), 8).equals("paired"));
        for (byte[] bad : new byte[][]{{-1,0,0,1},{0,0,0,2,1},{0,0,0,9}})
            rejects(() -> Wire.frame(new DataInputStream(new ByteArrayInputStream(bad)), 8));
        check(Wire.revision("2", 1) == 2);
        for (String bad : new String[]{"", "0", "1", "-1", "01", "+2", "9223372036854775808"}) rejects(() -> Wire.revision(bad, 1));
        byte[] valid = pack('A','B',0);
        Wire.Snapshot s = new Wire.Snapshot(valid, "app");
        int[] index = s.files.get("index.html");
        check(index[1] == 1 && valid[index[0]] == 'B');
        check(new Wire.Snapshot(pack('C','B',0), "app").stylesOnly(s));
        check(!new Wire.Snapshot(pack('C','D',0), "app").stylesOnly(s));
        rejects(() -> new Wire.Snapshot(valid, "wrong"));
        rejects(() -> new Wire.Snapshot(pack('A','B',1), "app"));
        rejects(() -> new Wire.Snapshot(Arrays.copyOf(valid, valid.length-1), "app"));
        Wire.Offer invite = new Wire.Offer(offer, 80);
        out.reset();
        DataOutputStream reply = new DataOutputStream(out);
        rejects(() -> Wire.enroll(frames("pending"), reply, invite));
        out.reset();
        Wire.enroll(frames("paired"), reply, invite);
        check(Arrays.equals(out.toByteArray(), frames(invite.secret).readAllBytes()));
        out.reset();
        Receiver view = new Receiver();
        Wire.receive(frames("app","1",valid,"ping","2",pack('Z','B',0),"revoked"), reply, "app", view);
        check(!view.grant && view.last == 2 && Arrays.equals(out.toByteArray(), frames("1","pong","2").readAllBytes()));
        out.reset();
        rejects(() -> Wire.receive(frames("other","1",valid), reply, "app", new Receiver()));
        view = new Receiver(); view.fail = true;
        Receiver broken = view;
        rejects(() -> Wire.receive(frames("app","1",valid), reply, "app", broken));
        check(out.size() == 0);
        rejects(() -> Wire.receive(frames("app","1",valid,"1",valid), reply, "app", new Receiver()));
        check(Arrays.equals(out.toByteArray(), frames("1").readAllBytes()));
        Random mutations = new Random(47101);
        for (byte[] seed : new byte[][]{valid, Wire.utf8(offer), frames("ping").readAllBytes()}) {
            for (int i = 0; i < 512; i++) {
                byte[] data = seed.clone();
                data[mutations.nextInt(data.length)] ^= (byte)(1 + mutations.nextInt(255));
                AndroidWireFuzz.fuzzerTestOneInput(data);
            }
        }
        System.out.println("Android enrollment, framing, grant, revision, snapshot JNI and render-ack contracts passed");
    }
}
