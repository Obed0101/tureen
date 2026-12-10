package dev.tureen.host;

import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import java.security.KeyPairGenerator;
import java.security.KeyStore;
import java.security.cert.Certificate;
import java.security.cert.X509Certificate;
import java.security.spec.ECGenParameterSpec;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Enumeration;
import java.util.List;
import javax.net.ssl.SSLContext;

final class PairTrust {
    private static final String STORE = "AndroidKeyStore";
    private static final String DEVICE = "tureen.device.v1";
    private static final String GRANT = "tureen.preview.v1:";

    private static KeyStore store() throws Exception {
        KeyStore ks = KeyStore.getInstance(STORE);
        ks.load(null);
        return ks;
    }

    private static KeyStore identity() throws Exception {
        KeyStore ks = store();
        if (!ks.containsAlias(DEVICE)) {
            KeyPairGenerator gen = KeyPairGenerator.getInstance(KeyProperties.KEY_ALGORITHM_EC, STORE);
            gen.initialize(new KeyGenParameterSpec.Builder(DEVICE, KeyProperties.PURPOSE_SIGN)
                    .setAlgorithmParameterSpec(new ECGenParameterSpec("secp256r1"))
                    // TLS providers may pass the already hashed handshake transcript for signing.
                    .setDigests(KeyProperties.DIGEST_SHA256, KeyProperties.DIGEST_NONE)
                    .build());
            gen.generateKeyPair();
        }
        return ks;
    }

    static synchronized String devicePin() throws Exception {
        return PinnedPeer.pin((X509Certificate) identity().getCertificate(DEVICE));
    }

    static synchronized SSLContext context(String pin) throws Exception {
        // A new context per connection prevents cross-grant session resumption.
        return PinnedPeer.context(identity(), null, pin);
    }

    private static String grantAlias(String project, String pin) {
        if (project == null || !project.matches("[A-Za-z0-9._-]{1,200}")
                || pin == null || !pin.matches("[0-9a-f]{64}"))
            throw new IllegalArgumentException("Invalid project grant");
        return GRANT + project + " " + pin;
    }

    static synchronized void grant(String project, String pin) throws Exception {
        String alias = grantAlias(project, pin);
        KeyStore ks = store();
        // This private certificate entry is a grant record, not a CA. Bind it to the current
        // device identity so loss/replacement of the device key cannot resurrect previous trust.
        Certificate device = ks.getCertificate(DEVICE);
        if (device == null) throw new IllegalStateException("Device identity missing");
        ks.setCertificateEntry(alias, device);
    }

    static synchronized boolean trusted(String project, String pin) throws Exception {
        KeyStore ks = store();
        Certificate device = ks.getCertificate(DEVICE);
        return device != null && device.equals(ks.getCertificate(grantAlias(project, pin)));
    }

    static synchronized void forget(String project, String pin) throws Exception {
        KeyStore ks = store();
        String alias = grantAlias(project, pin);
        if (ks.containsAlias(alias)) ks.deleteEntry(alias);
    }

    static synchronized List<String> grants() throws Exception {
        KeyStore ks = store();
        Certificate device = ks.getCertificate(DEVICE);
        List<String> result = new ArrayList<>();
        if (device == null) return result;
        for (Enumeration<String> it = ks.aliases(); it.hasMoreElements();) {
            String alias = it.nextElement();
            if (!alias.startsWith(GRANT)) continue;
            String grant = alias.substring(GRANT.length());
            if (grant.matches("[A-Za-z0-9._-]{1,200} [0-9a-f]{64}") && device.equals(ks.getCertificate(alias)))
                result.add(grant);
        }
        Collections.sort(result);
        return result;
    }
}
