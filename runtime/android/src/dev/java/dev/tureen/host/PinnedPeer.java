package dev.tureen.host;

import java.io.IOException;
import java.security.AlgorithmParameters;
import java.security.GeneralSecurityException;
import java.security.KeyStore;
import java.security.MessageDigest;
import java.security.PublicKey;
import java.security.cert.CertificateException;
import java.security.cert.X509Certificate;
import java.security.interfaces.ECPublicKey;
import java.security.spec.ECGenParameterSpec;
import java.security.spec.ECParameterSpec;
import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.TrustManager;
import javax.net.ssl.X509TrustManager;

// The offer or a local project grant supplies the only trust anchor.
final class PinnedPeer implements X509TrustManager {
    private final String pin;
    private final ECParameterSpec p256;

    PinnedPeer(String pin) throws GeneralSecurityException {
        if (pin == null || !pin.matches("[0-9a-f]{64}")) throw new CertificateException("Invalid pin");
        this.pin = pin;
        AlgorithmParameters ec = AlgorithmParameters.getInstance("EC");
        ec.init(new ECGenParameterSpec("secp256r1"));
        p256 = ec.getParameterSpec(ECParameterSpec.class);
    }

    static String pin(X509Certificate cert) throws GeneralSecurityException {
        byte[] digest = MessageDigest.getInstance("SHA-256").digest(cert.getPublicKey().getEncoded());
        StringBuilder hex = new StringBuilder(64);
        for (byte b : digest) {
            hex.append(Character.forDigit((b & 255) >>> 4, 16)).append(Character.forDigit(b & 15, 16));
        }
        return hex.toString();
    }

    private void verify(X509Certificate[] chain) throws CertificateException {
        if (chain == null || chain.length != 1) throw new CertificateException("Expected one self-signed certificate");
        X509Certificate cert = chain[0];
        if (cert == null || !cert.getIssuerX500Principal().equals(cert.getSubjectX500Principal()))
            throw new CertificateException("Not self-issued");
        cert.checkValidity();
        PublicKey key = cert.getPublicKey();
        if (!(key instanceof ECPublicKey)) throw new CertificateException("Not an EC key");
        ECParameterSpec ec = ((ECPublicKey) key).getParams();
        if (ec == null || !p256.getCurve().equals(ec.getCurve()) || !p256.getGenerator().equals(ec.getGenerator())
                || !p256.getOrder().equals(ec.getOrder()) || p256.getCofactor() != ec.getCofactor())
            throw new CertificateException("Not a P-256 key");
        try {
            if (!pin.equals(pin(cert))) throw new CertificateException("Unrecognized peer");
            cert.verify(key);
        } catch (GeneralSecurityException e) {
            throw new CertificateException("Invalid peer certificate", e);
        }
    }

    @Override public void checkClientTrusted(X509Certificate[] chain, String authType) throws CertificateException {
        verify(chain);
    }
    @Override public void checkServerTrusted(X509Certificate[] chain, String authType) throws CertificateException {
        verify(chain);
    }
    @Override public X509Certificate[] getAcceptedIssuers() { return new X509Certificate[0]; }

    static SSLContext context(KeyStore identity, char[] password, String pin) throws GeneralSecurityException {
        KeyManagerFactory km = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm());
        km.init(identity, password);
        SSLContext tls = SSLContext.getInstance("TLSv1.3");
        tls.init(km.getKeyManagers(), new TrustManager[]{new PinnedPeer(pin)}, null);
        return tls;
    }

    static void handshake(SSLSocket socket, boolean server) throws IOException {
        socket.setUseClientMode(!server);
        socket.setEnabledProtocols(new String[]{"TLSv1.3"});
        if (server) socket.setNeedClientAuth(true);
        socket.startHandshake();
    }
}
