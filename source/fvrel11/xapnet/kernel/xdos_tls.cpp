// 0125 TLS client on mbedTLS 3.6 (see xdos_tls_api.h), linked into the XAPP that uses it
// (Browser). / 用 mbedTLS 做的 TLS 用戶端，連進使用它的 XAPP（Browser）。
#include "xdos_tls_api.h"
#include <circle/net/socket.h>
#include <circle/net/in.h>
#include <circle/netdevice.h>
#include <circle/sched/scheduler.h>
#include <circle/timer.h>
#include <circle/alloc.h>
#include <circle/string.h>
#include <circle/util.h>
#include <fatfs/ff.h>
#include <stdarg.h>

#include "mbedtls/platform.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"
#include "mbedtls/debug.h"
#include <circle/logger.h>

// Entropy for mbedTLS: the BCM2837 hardware random number generator. / 硬體亂數。
extern "C" unsigned xdos_random32(void);   // kernel export (BCM2837 RNG)
extern "C" int mbedtls_hardware_poll(void *, unsigned char *output, size_t length, size_t *produced)
{
    size_t i = 0;
    while (i < length) {
        const u32 r = xdos_random32();
        for (unsigned b = 0; b < 4 && i < length; ++b) output[i++] = (unsigned char)(r >> (8 * b));
    }
    *produced = length;
    return 0;
}

namespace {

int Vsnprintf(char *out, size_t size, const char *format, va_list args)
{
    CString s;
    s.FormatV(format, args);
    const char *t = (const char *)s;
    const size_t n = strlen(t);
    if (size) {
        const size_t copy = n < size - 1 ? n : size - 1;
        memcpy(out, t, copy);
        out[copy] = 0;
    }
    return (int)n;
}

int Snprintf(char *out, size_t size, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    const int n = Vsnprintf(out, size, format, args);
    va_end(args);
    return n;
}

void *Calloc(size_t count, size_t size) { return calloc(count, size); }
void Free(void *p) { if (p) free(p); }

bool initialized;
mbedtls_entropy_context entropy;
mbedtls_ctr_drbg_context drbg;
mbedtls_x509_crt caChain;
bool haveCa;

bool Init()
{
    if (initialized) return true;
    mbedtls_platform_set_calloc_free(Calloc, Free);
    mbedtls_platform_set_snprintf(Snprintf);
    mbedtls_platform_set_vsnprintf(Vsnprintf);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    static const unsigned char personal[] = "XDOS TLS";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, personal, sizeof personal - 1))
        return false;
    // Trusted roots (PEM bundle) from the SD card, if the user put one there. / SD 卡上的根憑證。
    mbedtls_x509_crt_init(&caChain);
    FIL f;
    if (f_open(&f, "SD:/XDOS/CERTS/CA.PEM", FA_READ) == FR_OK) {
        const FSIZE_t size = f_size(&f);
        if (size > 0 && size < 1024 * 1024) {
            auto *pem = static_cast<unsigned char *>(malloc(size + 1));
            UINT got = 0;
            if (pem && f_read(&f, pem, (UINT)size, &got) == FR_OK && got == size) {
                pem[size] = 0;
                // Parse errors of single certificates are tolerated (count > 0 is enough).
                mbedtls_x509_crt_parse(&caChain, pem, size + 1);
                haveCa = caChain.version != 0;
            }
            free(pem);
        }
        f_close(&f);
    }
    initialized = true;
    return true;
}

// mbedTLS debug lines (level <= 1: errors) to the console log. / 除錯訊息寫到 console log。
void DebugLine(void *, int, const char *file, int line, const char *text)
{
    if (strstr(text, "-0x7880")) return;   // peer close_notify: normal end / 正常結束
    const char *leaf = file;
    for (const char *p = file; *p; ++p) if (*p == '/') leaf = p + 1;
    CLogger::Get()->Write("TLS", LogWarning, "%s:%d %s", leaf, line, text);
}

} // namespace

struct XdosTls {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    CSocket *socket;
    char info[128];
    // Circle's CSocket::Receive needs a buffer of at least one frame and drops what does
    // not fit, while mbedTLS reads a few bytes at a time: keep one frame here.
    // Circle 的 Receive 要整個 frame 大小的緩衝，mbedTLS 只讀幾個 byte，所以先收進這裡。
    unsigned char rx[FRAME_BUFFER_SIZE];
    unsigned rxLength, rxUsed;
};

namespace {

int BioSend(void *ctx, const unsigned char *data, size_t size)
{
    const int n = static_cast<XdosTls *>(ctx)->socket->Send(data, (unsigned)size, MSG_DONTWAIT);
    if (n > 0) return n;
    if (n == 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

int BioRecv(void *ctx, unsigned char *data, size_t size)
{
    auto *t = static_cast<XdosTls *>(ctx);
    if (t->rxUsed == t->rxLength) {
        const int n = t->socket->Receive(t->rx, sizeof t->rx, MSG_DONTWAIT);
        if (n == 0) return MBEDTLS_ERR_SSL_WANT_READ;
        if (n < 0) return 0;   // peer closed (Circle reports < 0) / 對方關閉
        t->rxLength = (unsigned)n;
        t->rxUsed = 0;
    }
    unsigned n = t->rxLength - t->rxUsed;
    if (n > size) n = (unsigned)size;
    memcpy(data, t->rx + t->rxUsed, n);
    t->rxUsed += n;
    return (int)n;
}

void Reason(int code, const char *what, char *error, unsigned size)
{
    if (!error || !size) return;
    char text[96];
    mbedtls_strerror(code, text, sizeof text);
    Snprintf(error, size, "%s: %s (-0x%04X)", what, text, (unsigned)-code);
}

} // namespace

extern "C" XdosTls *xdos_tls_open(void *socket, const char *host, unsigned timeout_ms,
                                  int (*alive)(void *), void *ctx, char *error, unsigned errorSize)
{
    if (error && errorSize) error[0] = 0;
    if (!socket || !host) return nullptr;
    if (!Init()) { Snprintf(error, errorSize, "TLS: random generator failed"); return nullptr; }
    auto *t = static_cast<XdosTls *>(calloc(1, sizeof(XdosTls)));
    if (!t) { Snprintf(error, errorSize, "TLS: out of memory"); return nullptr; }
    t->socket = static_cast<CSocket *>(socket);
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);
    int r = mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    if (!r) {
        mbedtls_ssl_conf_rng(&t->conf, mbedtls_ctr_drbg_random, &drbg);
        mbedtls_ssl_conf_dbg(&t->conf, DebugLine, nullptr);
        mbedtls_debug_set_threshold(1);
        // With a CA bundle: verify the chain (optional mode, so the result can be reported
        // and only a mismatch stops the page). / 有根憑證就驗證。
        mbedtls_ssl_conf_authmode(&t->conf, haveCa ? MBEDTLS_SSL_VERIFY_REQUIRED : MBEDTLS_SSL_VERIFY_NONE);
        if (haveCa) mbedtls_ssl_conf_ca_chain(&t->conf, &caChain, nullptr);
        r = mbedtls_ssl_setup(&t->ssl, &t->conf);
    }
    if (!r) r = mbedtls_ssl_set_hostname(&t->ssl, host);
    if (r) {
        Reason(r, "TLS setup", error, errorSize);
        xdos_tls_close(t);
        return nullptr;
    }
    mbedtls_ssl_set_bio(&t->ssl, t, BioSend, BioRecv, nullptr);
    const unsigned start = CTimer::GetClockTicks();
    while ((r = mbedtls_ssl_handshake(&t->ssl)) != 0) {
        if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) {
            Reason(r, "TLS handshake", error, errorSize);
            const uint32_t flags = mbedtls_ssl_get_verify_result(&t->ssl);
            if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && flags && flags != (uint32_t)-1) {
                char why[160];
                mbedtls_x509_crt_verify_info(why, sizeof why, "", flags);
                for (char *p = why; *p; ++p) if (*p == '\n') *p = ' ';
                Snprintf(error, errorSize, "Certificate not trusted: %s", why);
            }
            xdos_tls_close(t);
            return nullptr;
        }
        if ((alive && !alive(ctx)) || CTimer::GetClockTicks() - start > timeout_ms * 1000U) {
            Snprintf(error, errorSize, alive && !alive(ctx) ? "TLS: cancelled" : "TLS handshake timeout");
            xdos_tls_close(t);
            return nullptr;
        }
        CScheduler::Get()->MsSleep(5);
    }
    Snprintf(t->info, sizeof t->info, "%s %s, %s", mbedtls_ssl_get_version(&t->ssl),
             mbedtls_ssl_get_ciphersuite(&t->ssl),
             haveCa ? "certificate verified" : "certificate NOT verified (no SD:/XDOS/CERTS/CA.PEM)");
    return t;
}

extern "C" int xdos_tls_send(XdosTls *t, const void *data, unsigned size)
{
    if (!t) return -1;
    const unsigned start = CTimer::GetClockTicks();
    for (;;) {
        const int r = mbedtls_ssl_write(&t->ssl, static_cast<const unsigned char *>(data), size);
        if (r >= 0) return r;
        if (r != MBEDTLS_ERR_SSL_WANT_WRITE && r != MBEDTLS_ERR_SSL_WANT_READ) return -1;
        if (CTimer::GetClockTicks() - start > 5000000U) return -1;
        CScheduler::Get()->MsSleep(5);
    }
}

extern "C" int xdos_tls_recv(XdosTls *t, void *data, unsigned size)
{
    if (!t) return -1;
    const int r = mbedtls_ssl_read(&t->ssl, static_cast<unsigned char *>(data), size);
    if (r > 0) return r;
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;
    return -1;   // 0 (EOF), close_notify or error
}

extern "C" const char *xdos_tls_info(XdosTls *t) { return t ? t->info : ""; }

extern "C" void xdos_tls_close(XdosTls *t)
{
    if (!t) return;
    mbedtls_ssl_close_notify(&t->ssl);
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    free(t);
}
