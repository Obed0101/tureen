package dev.tureen.host;

import java.io.*;
import java.net.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.KeyStore;
import java.util.concurrent.TimeUnit;
import javax.net.ssl.*;

public final class LinuxPeerTest {
    public static void main(String[] args) throws Exception {
        char[] password = System.getenv("PAIR_TEST_PASS").toCharArray();
        KeyStore device = KeyStore.getInstance("PKCS12");
        try (InputStream input = Files.newInputStream(Path.of(args[0], "device.p12"))) {
            device.load(input, password);
        }
        Process host = new ProcessBuilder(args[1]).redirectError(ProcessBuilder.Redirect.INHERIT).start();
        try (ServerSocket listen = new ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"));
             BufferedReader pipe = new BufferedReader(new InputStreamReader(host.getInputStream(), StandardCharsets.UTF_8))) {
            listen.setSoTimeout(10000);
            Wire.Offer offer = new Wire.Offer(pipe.readLine(), System.currentTimeMillis()/1000);
            SSLContext tls = PinnedPeer.context(device, password, offer.pin);
            try (SSLSocket s = (SSLSocket)tls.getSocketFactory().createSocket()) {
                s.connect(Wire.address(offer.address), 5000);
                s.setSoTimeout(5000);
                PinnedPeer.handshake(s, false);
                Wire.enroll(new DataInputStream(s.getInputStream()), new DataOutputStream(s.getOutputStream()), offer);
            }
            try (PrintWriter writer = new PrintWriter(host.getOutputStream(), true)) { writer.println(listen.getLocalPort()); }
            WireTest.Receiver view = new WireTest.Receiver();
            SSLContext session = PinnedPeer.context(device, password, offer.pin);
            try (Socket raw = listen.accept(); SSLSocket s = (SSLSocket)session.getSocketFactory()
                    .createSocket(raw, "127.0.0.1", raw.getPort(), true)) {
                s.setSoTimeout(5000);
                PinnedPeer.handshake(s, true);
                Wire.receive(new DataInputStream(s.getInputStream()), new DataOutputStream(s.getOutputStream()),
                    offer.project, view);
            }
            if (view.last != 2 || view.grant || !host.waitFor(5, TimeUnit.SECONDS) || host.exitValue() != 0)
                throw new AssertionError("Linux preview did not complete");
            System.out.println("Linux OpenSSL / JVM: enrolled, two revisions applied and acknowledged, ping/pong, revoked");
        } finally { host.destroyForcibly(); }
    }
}
