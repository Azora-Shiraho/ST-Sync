package stsync.android;

import java.security.cert.CertificateExpiredException;
import java.security.cert.CertificateNotYetValidException;

/** Presentation only: callers still reject the failed TLS handshake. */
public final class NativeCertificateFailure {
    private NativeCertificateFailure() {}

    public static String message(Throwable failure) {
        // Bound traversal even for malformed/cyclic exception chains.
        for (int depth = 0; failure != null && depth < 16; depth++, failure = failure.getCause()) {
            if (failure instanceof CertificateNotYetValidException) {
                return "电脑证书尚未生效，请核对电脑与手机的时间，稍后重试连接。";
            }
            if (failure instanceof CertificateExpiredException) {
                return "电脑证书已经过期，请核对两端时间和设备身份后再连接。";
            }
        }
        return null;
    }
}
