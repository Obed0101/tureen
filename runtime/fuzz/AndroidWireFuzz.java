package dev.tureen.host;

import java.io.*;
import java.nio.charset.StandardCharsets;

// Byte-array entry point for JVM fuzzers. No device, network, grants or UI.
public final class AndroidWireFuzz {
    public static void fuzzerTestOneInput(byte[] data) {
        if (data.length > 65536) return;
        try (DataInputStream in = new DataInputStream(new ByteArrayInputStream(data))) {
            byte[] body = Wire.frame(in, data.length);
            if (data.length - in.available() != body.length + 4) throw new AssertionError();
        } catch (IOException rejected) {}
        if (data.length <= 1024) Wire.parseOffer(data, 100);
        if (data.length <= 20) {
            try { Wire.revision(new String(data, StandardCharsets.US_ASCII), 0); }
            catch (IOException rejected) {}
        }
        try {
            Wire.Snapshot s = new Wire.Snapshot(data, "app");
            for (int[] r : s.files.values())
                if (r[0] < 0 || r[1] < 0 || r[0] > data.length-r[1]) throw new AssertionError();
        } catch (IOException rejected) {}
    }
}
