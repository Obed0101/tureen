package dev.tureen.host;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.KeyStore;
import java.security.cert.CertificateException;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLSocket;

public final class PairTrustTest {
    private static final char[] PASSWORD = System.getenv("PAIR_TEST_PASS").toCharArray();

    private static KeyStore read(Path dir, String name) throws Exception {
        KeyStore store = KeyStore.getInstance("PKCS12");
        try (InputStream input = Files.newInputStream(dir.resolve(name + ".p12"))) {
            store.load(input, PASSWORD);
        }
        return store;
    }

    private static X509Certificate cert(KeyStore ks) throws Exception {
        return (X509Certificate) ks.getCertificate("identity");
    }

    private static void rejectCertificate(X509Certificate cert, String pin) throws Exception {
        PinnedPeer verifier = new PinnedPeer(pin);
        try {
            verifier.checkServerTrusted(new X509Certificate[]{cert}, "EC");
            throw new AssertionError("Accepted invalid certificate");
        } catch (CertificateException expected) { }
    }

    // A TLS 1.3 client may return from startHandshake before the server rejects its
    // certificate. Require a byte from the authenticated server, not just a local handshake.
    private static boolean exchange(SSLContext srv, SSLContext dev, boolean oldProtocol) throws Exception {
        InetAddress loopback = InetAddress.getLoopbackAddress();
        try (ServerSocket listener = new ServerSocket(0, 1, loopback)) {
            listener.setSoTimeout(5000);
            FutureTask<Boolean> server = new FutureTask<>(() -> {
                try (Socket raw = listener.accept(); SSLSocket socket = (SSLSocket)
                        srv.getSocketFactory().createSocket(raw, loopback.getHostAddress(), raw.getPort(), true)) {
                    socket.setSoTimeout(5000);
                    PinnedPeer.handshake(socket, true);
                    socket.getOutputStream().write(42);
                    socket.getOutputStream().flush();
                    return true;
                } catch (IOException rejected) { return false; }
            });
            Thread thread = new Thread(server);
            thread.setDaemon(true);
            thread.start();
            boolean accepted;
            try (SSLSocket socket = (SSLSocket) dev.getSocketFactory().createSocket(loopback, listener.getLocalPort())) {
                socket.setSoTimeout(5000);
                if (oldProtocol) {
                    socket.setEnabledProtocols(new String[]{"TLSv1.2"});
                    socket.startHandshake();
                } else {
                    PinnedPeer.handshake(socket, false);
                }
                accepted = socket.getInputStream().read() == 42;
            } catch (IOException rejected) { accepted = false; }
            return server.get(6, TimeUnit.SECONDS) && accepted;
        }
    }

    public static void main(String[] args) throws Exception {
        Path dir = Path.of(args[0]);
        KeyStore host = read(dir, "host"), device = read(dir, "device");
        String hostPin = PinnedPeer.pin(cert(host)), devicePin = PinnedPeer.pin(cert(device));
        SSLContext hostTls = PinnedPeer.context(host, PASSWORD, devicePin);
        SSLContext deviceTls = PinnedPeer.context(device, PASSWORD, hostPin);
        if (!exchange(hostTls, deviceTls, false)) throw new AssertionError("Valid mutual TLS 1.3 failed");
        if (exchange(hostTls, PinnedPeer.context(device, PASSWORD, devicePin), false))
            throw new AssertionError("Accepted wrong server pin");
        if (exchange(PinnedPeer.context(host, PASSWORD, hostPin), deviceTls, false))
            throw new AssertionError("Accepted wrong client pin");
        KeyStore empty = KeyStore.getInstance("PKCS12");
        empty.load(null, PASSWORD);
        if (exchange(hostTls, PinnedPeer.context(empty, PASSWORD, hostPin), false))
            throw new AssertionError("Accepted missing client identity");
        if (exchange(hostTls, deviceTls, true)) throw new AssertionError("Accepted TLS 1.2");
        for (String name : new String[]{"other-curve", "expired"}) {
            X509Certificate peer = cert(read(dir, name));
            rejectCertificate(peer, PinnedPeer.pin(peer));
        }
        byte[] altered = cert(host).getEncoded();
        altered[altered.length - 1] ^= 1;
        X509Certificate invalid = (X509Certificate) CertificateFactory.getInstance("X.509")
                .generateCertificate(new ByteArrayInputStream(altered));
        rejectCertificate(invalid, hostPin);
        System.out.println("8 pairing trust checks passed (JVM; not Android Keystore)");
    }
}
