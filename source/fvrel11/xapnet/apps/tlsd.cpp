// 0129 TLS service module (Z7TLS.XAPP): mbedTLS 3.6 + kernel/xdos_tls.cpp, built with the
// functions renamed xdos_tlsm_*. The kernel loads it on the first xdos_tls_open(); the
// entry hands the functions to the kernel and returns (no window, no task).
// TLS 服務模組：入口把函式交給核心後返回（沒有視窗）。
#include "xdos_sdk_v1.h"
#include "xdos_tls_api.h"

extern "C" XdosTls *xdos_tlsm_open(void *socket, const char *host, unsigned timeout_ms,
                                   int (*alive)(void *ctx), void *ctx, char *error, unsigned error_size);
extern "C" int xdos_tlsm_send(XdosTls *tls, const void *data, unsigned size);
extern "C" int xdos_tlsm_recv(XdosTls *tls, void *data, unsigned size);
extern "C" const char *xdos_tlsm_info(XdosTls *tls);
extern "C" void xdos_tlsm_close(XdosTls *tls);

static XdosTlsOps ops;   // filled at run time (no static initializers in modules)

extern "C" int32_t xapp_entry(const XdosHostApiV1 *api)
{
    if (!api || api->abi_version != XDOS_ABI_VERSION) return -1;
    ops.struct_bytes = sizeof ops;
    ops.open = xdos_tlsm_open;
    ops.send = xdos_tlsm_send;
    ops.recv = xdos_tlsm_recv;
    ops.info = xdos_tlsm_info;
    ops.close = xdos_tlsm_close;
    return xdos_tls_provide(&ops);
}
