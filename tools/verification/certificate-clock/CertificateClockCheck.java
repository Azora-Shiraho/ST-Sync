package stsync.android;

import java.nio.file.Files;
import java.nio.file.Path;
import java.security.cert.CertificateFactory;
import java.security.cert.CertificateExpiredException;
import java.security.cert.CertificateNotYetValidException;
import java.security.cert.X509Certificate;
import java.util.Date;
import javax.net.ssl.SSLHandshakeException;

public final class CertificateClockCheck {
    private static int checks;
    private static void check(boolean ok, String name) {
        if (!ok) throw new AssertionError(name);
        System.out.println("PASS " + name);
        checks++;
    }
    public static void main(String[] args) throws Exception {
        X509Certificate cert;
        try (var stream = Files.newInputStream(Path.of(args[0]))) {
            cert = (X509Certificate) CertificateFactory.getInstance("X.509").generateCertificate(stream);
        }
        cert.verify(cert.getPublicKey());
        check(true, "real Windows certificate signature");
        long start = cert.getNotBefore().getTime();
        try {
            cert.checkValidity(new Date(start - 2000));
            throw new AssertionError("two-second-behind peer must reject");
        } catch (CertificateNotYetValidException expected) {
            var tls = new SSLHandshakeException("handshake failed");
            tls.initCause(expected);
            check(NativeCertificateFailure.message(tls).contains("尚未生效"), "nested TLS failure is actionable");
        }
        cert.checkValidity(new Date(start));
        check(true, "exact NotBefore boundary accepted by JDK");
        cert.checkValidity(new Date(start + 10000));
        check(true, "natural waiting makes same certificate valid");
        try {
            cert.checkValidity(new Date(cert.getNotAfter().getTime() + 1));
            throw new AssertionError("expired certificate must reject");
        } catch (CertificateExpiredException expected) {
            check(NativeCertificateFailure.message(expected).contains("已经过期"), "expired certificate still rejected");
        }
        check(NativeCertificateFailure.message(new SSLHandshakeException("wrong fingerprint")) == null,
            "unrelated TLS or fingerprint failure not reclassified");
        check(NativeCertificateFailure.message(null) == null, "null failure");
        var first = new Exception();
        var second = new Exception();
        first.initCause(second); second.initCause(first);
        check(NativeCertificateFailure.message(first) == null, "cyclic cause bounded");
        System.out.println(checks + " checks passed; no clock, validity or trust rule changed");
    }
}
