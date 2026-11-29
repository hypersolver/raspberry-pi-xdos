/* 0125 TLS client API for XAPPs (HTTPS in the Browser, Arduino secure clients ...).
 * 0129: a kernel service. The kernel exports these functions; the code (mbedTLS 3.6) lives
 * in the TLS service module SD:/XDOS/INBOX/<prefix>TLS.XAPP, which the kernel loads into a
 * 320 KiB XAPP slot on the first xdos_tls_open() and unloads 30 s after the last
 * xdos_tls_close(). All apps share that one copy.
 * Call from a Circle task (it sleeps while waiting).
 * TLS 核心服務：核心提供 API，第一次連線時自動載入共用的 TLS 模組，閒置 30 秒後釋放。
 *
 * Certificates: when SD:/XDOS/CERTS/CA.PEM exists it is loaded once and the server
 * certificate chain is verified against it (dates are not checked: XDOS has no reliable
 * clock yet); without it the connection is encrypted but the server is NOT verified, and
 * xdos_tls_info() says so. */
#ifndef XDOS_TLS_API_H
#define XDOS_TLS_API_H
#ifdef __cplusplus
extern "C" {
#endif

typedef struct XdosTls XdosTls;

/* `socket` is a connected Circle CSocket (TCP). Runs the handshake; `alive` (optional) is
 * polled while waiting and stops it when it returns 0. On failure returns 0 and writes a
 * short reason into `error`. */
XdosTls *xdos_tls_open(void *socket, const char *host, unsigned timeout_ms,
                       int (*alive)(void *ctx), void *ctx, char *error, unsigned error_size);
/* Bytes sent, or < 0 on error. */
int xdos_tls_send(XdosTls *tls, const void *data, unsigned size);
/* > 0 bytes, 0 = nothing yet (try again later), < 0 = closed or error. */
int xdos_tls_recv(XdosTls *tls, void *data, unsigned size);
/* Protocol, cipher suite and whether the certificate was verified. */
const char *xdos_tls_info(XdosTls *tls);
void xdos_tls_close(XdosTls *tls);

/* 0129: the TLS service module hands its functions to the kernel (from its xapp_entry). */
typedef struct XdosTlsOps {
    unsigned struct_bytes;
    XdosTls *(*open)(void *socket, const char *host, unsigned timeout_ms,
                     int (*alive)(void *ctx), void *ctx, char *error, unsigned error_size);
    int (*send)(XdosTls *tls, const void *data, unsigned size);
    int (*recv)(XdosTls *tls, void *data, unsigned size);
    const char *(*info)(XdosTls *tls);
    void (*close)(XdosTls *tls);
} XdosTlsOps;
int xdos_tls_provide(const XdosTlsOps *ops);
/* Sessions open now (diagnostics). */
unsigned xdos_tls_sessions(void);

#ifdef __cplusplus
}
#endif
#endif
